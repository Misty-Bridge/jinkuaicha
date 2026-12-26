// Synthetic integration on a disposable host. No operator DB, cookies or environment bindings.
import { spawn, spawnSync } from "node:child_process";
import { createServer, request } from "node:http";
import { once } from "node:events";
import { createInterface } from "node:readline";
import { createHash } from "node:crypto";
import {
  copyFileSync,
  mkdirSync,
  readFileSync,
  writeFileSync,
  existsSync,
} from "node:fs";
import { isAbsolute, join, relative } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { check } from "./local.ts";

const setup = String.raw`
set -Eeuo pipefail
trap 'echo FAIL_LINE_$LINENO >&2' ERR
[[ $(id -u) == 0 && $(readlink /proc/self/ns/mnt) != $(readlink /proc/1/ns/mnt) && $(readlink /proc/self/ns/net) != $(readlink /proc/1/ns/net) ]]
qa=$PWD
root=$(realpath ../crates)
work=$(dirname "$(realpath "$0")")
mount --make-rprivate /
mount -t tmpfs -o size=384m,mode=755 tmpfs /run
ip link set lo up
cd /run
mkdir pg
tar -xzf "$work/pg.tgz" -C pg --no-same-owner --strip-components=2 package/native
ln -s libpq.so.5.14 pg/lib/libpq.so.5
for k in icudata icui18n icuuc; do ln -s "lib$k.so.60.2" "pg/lib/lib$k.so.60"; done
install -m 0755 "$qa/target/x86_64-unknown-linux-gnu/debug/jkc-server" app
install -d -m 0700 -o nobody data jkc-identity
run(){ setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin HOME=/run/data "$@"; }
pg(){ run LD_LIBRARY_PATH=/run/pg/lib "$@"; }
pg pg/bin/initdb -D data --no-locale -E UTF8 -U fixture_owner -A peer --auth-host=reject --no-sync >/dev/null
printf 'local jkc_identity jkc_accounts,jkc_modules,fixture_owner peer map=fixture\nlocal jkc_market jkc_market peer map=fixture\nlocal all all reject\n' >data/pg_hba.conf
printf 'fixture nobody jkc_accounts\nfixture nobody jkc_modules\nfixture nobody jkc_market\nfixture nobody fixture_owner\n' >data/pg_ident.conf
sql(){
 pg pg/bin/postgres --single -D data "$1" >/dev/null 2>sql-errors
 if grep -Eq 'ERROR:|FATAL:' sql-errors; then echo "FAIL schema $1"; exit 1; fi
}
printf '%s\n' 'CREATE ROLE jkc_accounts LOGIN;' 'CREATE ROLE jkc_modules LOGIN NOINHERIT;' 'CREATE ROLE jkc_market LOGIN;' 'CREATE DATABASE jkc_identity;' 'CREATE DATABASE jkc_market;' | sql postgres
{
 sed 's/--.*//' "$root/identity/migrations/0001_identity.sql" "$root/identity/migrations/0002_management.sql" "$root/identity/migrations/0003_sync_mail.sql" "$root/server/tools/accounts-grants.sql" "$root/formula/schema.sql" "$root/operations/schema.sql" "$root/server/tools/modules-grants.sql" | tr '\n' ' '
 echo
 echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;'
 echo "INSERT INTO jkc_ops.fund_projection(code,trade_date,close,nav,premium_rate) VALUES('000001',current_date,1.1,1,10);"
} | sql jkc_identity
{
 sed 's/--.*//' "$root/market/schema.sql" "$qa/seed.sql" | tr '\n' ' '
 echo
 echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;'
 echo 'GRANT SELECT ON fund_snapshot,fund_info,fund_daily,fund_fee,fund_holdings,fund_category,asset_master,asset_daily,fund_asset_map,trade_calendar,fund_est_verified TO jkc_market;'
} | sql jkc_market
ctl(){ pg pg/bin/pg_ctl -D data -w "$@" >/dev/null; }
pids=""
cleanup(){ for p in $pids; do kill -TERM "$p" 2>/dev/null || true; wait "$p" || true; done; if [[ -f data/postmaster.pid ]]; then ctl -m fast stop; fi; }
trap cleanup EXIT
ctl -l data/test.log -o "-h '' -k /run/jkc-identity -p 55439" start
start(){
 setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin HOME=/run/data JKC_BIND=127.0.0.1:$1 JKC_SERVICE_MODE="$2" DATABASE_URL="postgresql://$3@localhost:55439/$4?host=/run/jkc-identity" JKC_ALLOW_REGISTRATION="$5" /run/app </dev/null >/dev/null 2>status-$1 &
 pid=$!
 pids="$pids $pid"
 for i in {1..100}; do if grep -q 'listening on' status-$1; then return; fi; sleep 0.05; done
 echo "FAIL start $2";exit 1
}
start 18085 combined fixture_owner jkc_identity local-test
echo SEED
while read -r port packet; do
 case "$port" in
 GO)
  kill -TERM "$pid"; wait "$pid"; pids=""
  start 18086 accounts jkc_accounts jkc_identity 0
  start 18087 modules jkc_modules jkc_identity 0
  start 18088 market jkc_market jkc_market 0
  echo READY; continue;;
 18085|18086|18087|18088) ;;
 *) exit 2;;
 esac
 printf %s "$packet" | base64 -d | nc -w 10 127.0.0.1 "$port" | base64 -w0
 echo
done
`;
const host = "127.0.0.1";
const sha = (file: string) =>
  createHash("sha256").update(readFileSync(file)).digest("hex");
export async function split(
  work: string,
  bin: string,
  archive: string,
  input: { email: string; password: string },
  run,
) {
  check(
    process.platform === "win32" && isAbsolute(bin) && isAbsolute(archive),
    "local Windows paths",
  );
  check(
    sha(archive) ===
      "ac45a6e4657fc70176457b9c927c6af94db50b5de2ffd4483fa0443fb671c915",
    "PG archive",
  );
  check(
    sha(bin) ===
      "38c59ef4b19fe4cdaf2c76f47513d20cd2a5498e9c71b9335c869c71ab5c5cf3",
    "local Nginx binary",
  );
  const inventory = spawnSync(
    "tasklist.exe",
    ["/FI", "IMAGENAME eq nginx.exe", "/NH"],
    { windowsHide: true, encoding: "utf8" },
  );
  check(
    inventory.status === 0 &&
      !inventory.stdout.toLowerCase().includes("nginx.exe"),
    "nginx occupied",
  );
  const script = join(work, "split.sh");
  writeFileSync(script, setup.replaceAll("\r", ""));
  copyFileSync(archive, join(work, "pg.tgz"));
  const wsl = spawn(
    "wsl.exe",
    [
      "-d",
      "Ubuntu",
      "-u",
      "root",
      "--cd",
      process.cwd(),
      "--exec",
      "env",
      "-i",
      "PATH=/usr/sbin:/usr/bin:/bin",
      "unshare",
      "--mount",
      "--net",
      "--",
      "bash",
      relative(process.cwd(), script).replaceAll("\\", "/"),
    ],
    { windowsHide: true, stdio: ["pipe", "pipe", "pipe"] },
  );
  wsl.stderr.on("data", (chunk) => {
    const msg = String(chunk);
    for (const m of msg.matchAll(
      /FAIL_LINE_\d+|lib[\w.-]+\.so[\d.]*|command not found|Permission denied|No such file or directory|cannot execute/gi,
    ))
      console.log("fixture", m[0]);
  });
  const finished = once(wsl, "exit");
  wsl.stdin.on("error", () => {});
  const lines = createInterface({ input: wsl.stdout })[Symbol.asyncIterator]();
  let serial = Promise.resolve();
  async function line() {
    const result = await lines.next();
    check(
      !result.done && !!result.value,
      result.done ? "fixture ended" : "empty response",
    );
    if (
      /^FAIL (schema jkc_(market|identity)|start (accounts|combined|market|modules))$/.test(
        result.value!,
      )
    )
      check(false, result.value!);
    return result.value!;
  }
  const relay = (
    port: number,
    path: string,
    method = "GET",
    headers = new Headers(),
    body = Buffer.alloc(0),
  ) => {
    const task = serial.then(async () => {
      const h = [
        "Host: next.invalid",
        "Connection: close",
        "Content-Length: " + body.length,
      ];
      for (const key of ["accept", "content-type", "authorization"])
        if (headers.has(key)) h.push(key + ": " + headers.get(key));
      const frame = Buffer.concat([
        Buffer.from(
          method + " " + path + " HTTP/1.0\r\n" + h.join("\r\n") + "\r\n\r\n",
        ),
        body,
      ]);
      wsl.stdin.write(port + " " + frame.toString("base64") + "\n");
      const raw = Buffer.from(await line(), "base64");
      const offset = raw.indexOf("\r\n\r\n");
      check(offset > 0, "invalid local HTTP response");
      const [first, ...fields] = raw
        .subarray(0, offset)
        .toString()
        .split("\r\n");
      const status = Number(first.split(" ")[1]);
      const out = new Headers();
      for (const entry of fields) {
        const i = entry.indexOf(":");
        out.set(entry.slice(0, i), entry.slice(i + 1).trim());
      }
      return new Response(raw.subarray(offset + 4), { status, headers: out });
    });
    serial = task.then(
      () => {},
      () => {},
    );
    return task;
  };
  const listeners: ReturnType<typeof createServer>[] = [];
  const args = ["-p", work.replaceAll("\\", "/") + "/", "-c", "nginx.conf"];
  const options = {
    cwd: work,
    windowsHide: true,
    env: {
      PATH: process.env.PATH,
      SystemRoot: process.env.SystemRoot,
      TEMP: work,
      TMP: work,
    },
  };
  const pidfile = join(work, "next-origin.pid");
  let ng;
  try {
    check((await line()) === "SEED", "schema");
    const seed = await relay(
      18085,
      "/api/v1/auth/register",
      "POST",
      new Headers({ "content-type": "application/json" }),
      Buffer.from(JSON.stringify(input)),
    );
    check(seed.ok, "local synthetic registration " + seed.status);
    wsl.stdin.write("GO start\n");
    check((await line()) === "READY", "start three services");
    const guard = createServer();
    guard.listen(18090, host);
    await once(guard, "listening");
    await new Promise<void>((r) => guard.close(() => r()));
    for (const port of [18086, 18087, 18088]) {
      check((await relay(port, "/readyz")).ok, "readiness " + port);
      const proxy = createServer(async (req, res) => {
        try {
          const chunks: Buffer[] = [];
          for await (const chunk of req) chunks.push(chunk);
          const out = await relay(
            port,
            req.url!,
            req.method,
            new Headers(req.headers as Record<string, string>),
            Buffer.concat(chunks),
          );
          res
            .writeHead(out.status, {
              "content-type":
                out.headers.get("content-type") ?? "application/json",
              "cache-control": "no-store",
            })
            .end(Buffer.from(await out.arrayBuffer()));
        } catch {
          res.writeHead(502).end();
        }
      });
      proxy.listen(port, host);
      await once(proxy, "listening");
      listeners.push(proxy);
    }
    const caps = (
      await (await relay(18086, "/api/v1/auth/capabilities")).json()
    ).data;
    check(
      caps.mode === "accounts" &&
        ["registration", "recovery", "avatars", "management", "rules"].every(
          (k) => !caps[k],
        ),
      "isolated capabilities",
    );
    for (const [port, path] of [
      [18086, "funds"],
      [18087, "auth/me"],
      [18088, "settings"],
    ] as const)
      check(
        (await relay(port, "/api/v1/" + path)).status === 404,
        "route isolation",
      );
    mkdirSync(join(work, "logs"), { recursive: true });
    writeFileSync(
      join(work, "nginx.conf"),
      readFileSync("../ops/next-origin.conf", "utf8").replace(
        "/dev/null emerg",
        "logs/error.log emerg",
      ),
    );
    check(
      spawnSync(bin, [...args, "-t"], {
        ...options,
        stdio: "ignore",
        timeout: 5000,
      }).status === 0,
      "nginx config",
    );
    ng = spawn(bin, [...args, "-g", "daemon off;"], {
      ...options,
      stdio: "ignore",
    });
    const owned = () =>
      ng.exitCode === null &&
      existsSync(pidfile) &&
      Number(readFileSync(pidfile, "utf8").trim()) === ng.pid;
    for (let i = 0; i < 80 && !owned(); i++) await sleep(50);
    check(owned(), "nginx ownership");
    const direct = async (path: string, init: RequestInit = {}) =>
      new Promise<Response>((resolve, reject) => {
        const headers = new Headers(init.headers);
        headers.set("host", "next.invalid");
        const body = init.body
          ? Buffer.from(init.body as ArrayBuffer)
          : Buffer.alloc(0);
        if (body.length || init.method === "POST")
          headers.set("content-length", String(body.length));
        const req = request(
          {
            host,
            port: 18090,
            path,
            method: init.method,
            headers: Object.fromEntries(headers),
            agent: false,
            signal: AbortSignal.timeout(13000),
          },
          (res) => {
            const chunks: Buffer[] = [];
            res.on("data", (b) => chunks.push(b));
            res.on("end", () =>
              resolve(
                new Response(Buffer.concat(chunks), {
                  status: res.statusCode,
                  headers: res.headers as Record<string, string>,
                }),
              ),
            );
          },
        );
        req.on("error", reject);
        req.end(body);
      });
    let reachable = false;
    for (let i = 0; i < 40 && owned(); i++) {
      try {
        const health = await direct("/api/v1/health");
        if (health.status === 200) {
          reachable = true;
          break;
        }
      } catch {
        /* the worker may still be starting */
      }
      await sleep(100);
    }
    check(reachable && owned(), "startup status");
    console.log("PASS three Linux services, peer PG14, ready and isolated");
    await run(direct);
  } finally {
    if (
      ng &&
      ng.exitCode === null &&
      existsSync(pidfile) &&
      Number(readFileSync(pidfile, "utf8").trim()) === ng.pid
    ) {
      for (const signal of ["quit", "stop"]) {
        if (
          ng.exitCode !== null ||
          !existsSync(pidfile) ||
          Number(readFileSync(pidfile, "utf8").trim()) !== ng.pid
        )
          break;
        spawnSync(bin, [...args, "-s", signal], {
          ...options,
          stdio: "ignore",
          timeout: 5000,
        });
        for (let i = 0; i < 100 && ng.exitCode === null; i++) await sleep(50);
      }
    }
    for (const s of listeners) {
      s.closeAllConnections();
      await new Promise<void>((r) => s.close(() => r()));
    }
    wsl.stdin.end();
    const [status] = await finished;
    if (status !== 0) {
      process.exitCode = 1;
      console.log("WSL fixture exit", status);
    }
    if (ng) check(ng.exitCode === 0, "nginx cleanup");
  }
}
