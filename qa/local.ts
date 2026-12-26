import { spawn, execFileSync } from "node:child_process";
import { mkdtempSync, rmSync, readFileSync, existsSync } from "node:fs";
import { join, resolve, dirname } from "node:path";
import { fileURLToPath } from "node:url";
import { createServer } from "node:net";
import { once } from "node:events";

import { randomUUID } from "node:crypto";
import { pages } from "./pages.ts";

process.chdir(dirname(fileURLToPath(import.meta.url)));
const host = "127.0.0.1";
const env = {
  SystemRoot: process.env.SystemRoot,
  Path: process.env.Path,
  TEMP: process.env.TEMP,
  TMP: process.env.TMP,
};
export const origin = "https://qa.invalid";
export const check = (ok: unknown, msg: string) => {
  if (!ok) throw Object.assign(Error(msg), { name: "QaFailure" });
};
export const read = (file: string) => readFileSync(file, "utf8");
const shared = join(
  process.env.LOCALAPPDATA,
  "jkc-rust/postgres-bin/package/native/bin",
);
const bin = existsSync(join(shared, "pg_ctl.exe"))
  ? shared
  : resolve("node_modules/@embedded-postgres/windows-x64/native/bin");
const exec = (name: string, args: string[]) =>
  execFileSync(join(bin, name + ".exe"), args, {
    env,
    windowsHide: true,
    stdio: "ignore",
    timeout: 120000,
  });
async function port() {
  const s = createServer().listen(0, host);
  await once(s, "listening");
  const address = s.address();
  if (!address || typeof address === "string") throw Error("No local port");
  const n = address.port;
  await new Promise((done) => s.close(done));
  return n;
}
export async function database(run) {
  // Never use operator-supplied Postgres connection settings.
  for (const k of Object.keys(process.env))
    if (/^PG|^DATABASE_URL$/i.test(k)) delete process.env[k];
  const { Client } = await import("pg");
  const n = await port(),
    user = "qa_" + randomUUID().replaceAll("-", "");
  const url =
    "postgres://" + user + "@" + host + ":" + n + "/postgres?sslmode=disable";
  const dir = mkdtempSync(resolve(".pg-"));
  const admin = new Client({
    connectionString: url,
    connectionTimeoutMillis: 4000,
  });
  const qa = url.replace("/postgres?", "/qa?");
  const db = new Client({
    connectionString: qa,
    connectionTimeoutMillis: 4000,
  });
  let initialized = false;
  try {
    exec("initdb", [
      "-D",
      dir,
      "-U",
      user,
      "-A",
      "trust",
      "--locale=C",
      "-E",
      "SQL_ASCII",
      "--no-sync",
    ]);
    initialized = true;
    exec("pg_ctl", [
      "-D",
      dir,
      "-l",
      join(dir, "startup.txt"),
      "-o",
      "-F -h " + host + " -p " + n,
      "-w",
      "start",
    ]);
    await admin.connect();
    await admin.query("CREATE DATABASE qa ENCODING 'UTF8' TEMPLATE template0");
    await admin.end();
    await db.connect();
    for (const f of [
      "../crates/identity/migrations/0001_identity.sql",
      "../crates/identity/migrations/0002_management.sql",
      "../crates/identity/migrations/0003_sync_mail.sql",
      "../crates/market/schema.sql",
      "seed.sql",
    ])
      await db.query(read(f));
    console.log("PASS isolated PostgreSQL and synthetic fixtures");
    await run(db, qa);
  } finally {
    await db.end().catch(() => {});
    if (initialized && existsSync(join(dir, "postmaster.pid")))
      exec("pg_ctl", ["-D", dir, "-m", "fast", "-w", "stop"]);
    if (!existsSync(join(dir, "postmaster.pid")))
      rmSync(dir, { recursive: true, maxRetries: 5, retryDelay: 200 });
  }
}
export async function server(
  url,
  allow,
  run,
  mode = "combined",
  localQueue = false,
) {
  const file = resolve("target/debug/jkc-server.exe");
  check(existsSync(file), "build jkc-server first");
  const proc = spawn(file, [], {
    cwd: process.cwd(),
    env: {
      ...env,
      JKC_BIND: host + ":0",
      JKC_SERVICE_MODE: mode,
      JKC_ALLOWED_ORIGINS: origin,
      ...(allow && { JKC_ALLOW_REGISTRATION: "local-test" }),
      ...(localQueue && { JKC_MAIL_QUEUE: "enabled" }),
      ...(url && { DATABASE_URL: url }),
    },
    windowsHide: true,
    stdio: ["ignore", "ignore", "pipe"],
  });
  try {
    const address = await new Promise<string>((resolve, reject) => {
      const t = setTimeout(() => reject(Error("startup timeout")), 10000);
      let buf = "";
      proc.stderr.on("data", (b) => {
        buf += b;
        const m = buf.match(/listening on (127\.0\.0\.1:\d+)/);
        if (m) {
          clearTimeout(t);
          resolve("http://" + m[1]);
          buf = "";
        }
      });
      proc.once("exit", () => {
        clearTimeout(t);
        reject(Error("startup failed"));
      });
    });
    const direct = (path: string, init?: RequestInit) =>
      fetch(address + path, {
        ...init,
        signal: AbortSignal.timeout(15000),
        redirect: "error",
      });
    const proxy = pages(direct);
    async function api(
      path,
      status = 200,
      method = "GET",
      body,
      session,
      via = false,
    ) {
      const headers: Record<string, string> = {
        "Content-Type": "application/json",
      };
      if (session) headers.Authorization = "Bearer " + session.token;
      const init = {
        method,
        headers,
        body: body === undefined ? undefined : JSON.stringify(body),
      };
      const res = await (via
        ? proxy(new Request(origin + "/api/v1/" + path, init))
        : direct("/api/v1/" + path, init));
      const label = method + " " + path;
      check(
        res.status === status,
        label + " expected " + status + " got " + res.status,
      );
      check(
        res.headers.get("cache-control")?.includes("no-store"),
        label + " cache",
      );
      check(
        res.headers.get("content-type")?.includes("application/json"),
        label + " mime",
      );
      const obj = await res.json();
      check(
        status === 200
          ? obj.code === 0 && obj.message === "success"
          : obj.code === status,
        label + " envelope",
      );
      return obj;
    }
    await run({ api, direct, address });
  } finally {
    if (proc.exitCode === null && proc.signalCode === null) {
      const exit = once(proc, "exit");
      proc.kill();
      await exit;
    }
  }
}
