import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { cpSync, mkdtempSync, readFileSync } from "node:fs";

import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { chromium } from "../web/node_modules/playwright/index.mjs";
import { build } from "../web/node_modules/vite/dist/node/index.js";
import { database, server, check } from "./local.ts";
import { rmSync } from "node:fs";
import { randomUUID } from "node:crypto";

async function bundle(pin = "") {
  delete process.env.JKC_CLOSING_ENABLED;
  delete process.env.JKC_CLOSING_SHA256;
  if (pin) {
    process.env.JKC_CLOSING_ENABLED = "1";
    process.env.JKC_CLOSING_SHA256 = pin;
  }
  process.env.JKC_WEB_API_ORIGIN = "https://api.jinkuaicha.com";
  const result = await build({
    root: resolve("../web"),
    configLoader: "runner",
    envDir: false,
    logLevel: "silent",
    build: { write: false },
  });
  if (!("output" in result)) throw Error("Expected a single Vite bundle");
  check(
    !result.output.some(
      (a) => a.type === "chunk" && a.code.includes("api.jinkuaicha.com"),
    ),
    "upstream in browser bundle",
  );
  return new Map(
    result.output.map((a) => [
      "/" + a.fileName,
      a.type === "chunk" ? a.code : a.source,
    ]),
  );
}
const toolDir = process.argv[2];
assert.ok(
  toolDir,
  "Supply a directory with the pinned Wrangler and Miniflare installation",
);
const modules = resolve(toolDir, "node_modules");
const readJson = (file: string) => JSON.parse(readFileSync(file, "utf8"));
for (const [name, version] of Object.entries({
  wrangler: "4.177.0",
  miniflare: "5.20261217.1",
  workerd: "1.20261217.1",
})) {
  assert.equal(readJson(join(modules, name, "package.json")).version, version);
}
const work = mkdtempSync(resolve("target", "pages-"));
let stage = "setup";
try {
  const compatibilityDate = "2026-03-01";
  const assets = await bundle();
  cpSync("../web/functions", join(work, "functions"), { recursive: true });
  const env: NodeJS.ProcessEnv = {
    HOME: work,
    USERPROFILE: work,
    APPDATA: work,
    LOCALAPPDATA: work,
    XDG_CONFIG_HOME: work,
    TMP: work,
    TEMP: work,
    WRANGLER_SEND_METRICS: "false",
    WRANGLER_CHECK_UPDATE: "false",
    WRANGLER_HIDE_BANNER: "true",
    CI: "true",
  };
  for (const k of ["PATH", "SystemRoot", "ComSpec", "PATHEXT"])
    if (process.env[k]) env[k] = process.env[k];
  const build = spawnSync(
    process.execPath,
    [
      join(modules, "wrangler", "bin", "wrangler.js"),
      "pages",
      "functions",
      "build",
      "functions",
      "--outdir",
      "worker",
      "--output-config-path",
      "config.json",
      "--output-routes-path",
      "routes.json",
      "--compatibility-date",
      compatibilityDate,
    ],
    { cwd: work, env, windowsHide: true, timeout: 60000 },
  );
  assert.equal(build.status, 0, "Offline Wrangler build failed");
  const rules = readJson(join(work, "routes.json"));
  assert.deepEqual(rules.include, ["/api/*"]);
  assert.deepEqual(rules.exclude, []);
  assert.deepEqual(
    readJson(join(work, "config.json")).routes.map(
      (r: { routePath: string }) => r.routePath,
    ),
    ["/api/:path*"],
  );
  const {
    Miniflare,
    convertV4MiniflareOptions,
    Response: Reply,
  } = await import(
    pathToFileURL(join(modules, "miniflare", "dist", "src", "index.js")).href
  );
  const apiOrigin = "https://api.jinkuaicha.com";
  const input = { email: "chain@example.invalid", password: randomUUID() };
  const idx = process.argv.indexOf("--split");
  const isolated = idx >= 0;
  const mobile = process.argv.includes("--phone");
  check(
    !isolated || !process.argv.includes("--bench"),
    "use the combined 2176-row fixture for benchmarks",
  );
  const exercise = async (direct) => {
    let invalid = 0,
      revoked = 0,
      bytes = 0,
      replies = 0;
    const mf = new Miniflare(
      convertV4MiniflareOptions({
        host: "127.0.0.1",
        port: 0,
        https: true,
        cf: false,
        compatibilityDate,
        modules: true,
        modulesRoot: work,
        scriptPath: join(work, "worker", "index.js"),
        bindings: {
          JKC_API_ORIGIN: apiOrigin,
          ...(isolated && {
            JKC_ACCOUNT_MODE: "accounts",
            JKC_ACCOUNT_FEATURES: "rules",
          }),
        },
        outboundService: async (r: Request) => {
          const u = new URL(r.url);
          if (
            u.origin !== apiOrigin ||
            !u.pathname.startsWith("/api/v1/") ||
            r.headers.has("cookie") ||
            r.headers.has("x-jkc-session")
          ) {
            invalid++;
            return new Reply(null, { status: 502 });
          }
          const headers = new Headers();
          for (const name of ["authorization", "content-type", "accept"]) {
            const v = r.headers.get(name);
            if (v) headers.set(name, v);
          }
          const payload = await r.arrayBuffer();
          const response = await direct(u.pathname + u.search, {
            method: r.method,
            headers,
            body: payload.byteLength ? payload : undefined,
          });
          if (
            u.pathname.endsWith("/auth/logout") &&
            response.ok &&
            !payload.byteLength
          )
            revoked++;
          const data = await response.arrayBuffer();
          bytes += data.byteLength;
          replies++;
          return new Reply(data, {
            status: response.status,
            headers: {
              "content-type": response.headers.get("content-type"),
              "cache-control": response.headers.get("cache-control"),
            },
          });
        },
        serviceBindings: {
          ASSETS: async (r: Request) => {
            const path = new URL(r.url).pathname;
            if (path.startsWith("/api/")) invalid++;
            const data =
              assets.get(path === "/" ? "/index.html" : path) ??
              (/^\/(brand(-512)?\.png|manifest\.webmanifest)$/.test(path)
                ? readFileSync("../web/public" + path)
                : undefined);
            if (!data) return new Reply(null, { status: 404 });
            return new Reply(data, {
              headers: {
                "content-type": path.endsWith(".js")
                  ? "text/javascript"
                  : path.endsWith(".css")
                    ? "text/css"
                    : path.endsWith(".png")
                      ? "image/png"
                      : "text/html",
              },
            });
          },
        },
      }),
    );
    let browser;
    try {
      stage = "workerd";
      const url = await mf.ready;
      check(
        url.hostname === "127.0.0.1" && url.protocol === "https:",
        "loopback",
      );
      browser = await chromium.launch({
        channel: "chrome",
        args: [
          "--disable-background-networking",
          "--proxy-server=http://127.0.0.1:1",
          "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1",
        ],
      });
      const ctx = await browser.newContext({
        serviceWorkers: "block",
        ignoreHTTPSErrors: true,
        viewport: { width: mobile ? 390 : 1366, height: 844 },
        isMobile: mobile,
        hasTouch: mobile,
      });
      ctx.setDefaultTimeout(15000);
      await ctx.route("**/*", async (route) => {
        const r = route.request();
        if (
          new URL(r.url()).origin !== url.origin ||
          (await r.allHeaders()).authorization
        ) {
          invalid++;
          return route.abort();
        }
        await route.continue();
      });
      const page = await ctx.newPage();
      const btn = (name: string) =>
        page.getByRole("button", { name, exact: true });
      const rows = page.locator(mobile ? "article.fund" : "tbody tr");
      const metrics = async (name: string, start: number) => {
        const result = await page.evaluate(() =>
          [
            performance.getEntriesByType("navigation"),
            performance.getEntriesByType("resource"),
          ]
            .flat()
            .map((r: PerformanceResourceTiming) => [
              r.transferSize,
              r.decodedBodySize,
            ]),
        );
        const current = result.reduce(
          (v, n) => [v[0] + n[0], v[1] + n[1]],
          [0, 0],
        );
        console.log("UI", name, {
          ms: Math.round(performance.now() - start),
          transfer: current[0] - last[0],
          decoded: current[1] - last[1],
          upstream: bytes - prev,
          requests: replies - count,
        });
        last = current;
        prev = bytes;
        count = replies;
      };
      let last = [0, 0],
        prev = 0,
        count = 0;
      stage = "entry";
      let start = performance.now();
      await page.goto(url.origin + "/#/lof");
      await btn("同意并进入").click();
      await rows.nth(49).waitFor();
      await metrics(stage, start);
      stage = "next";
      start = performance.now();
      const first = await rows.allTextContents();
      await btn("下一页").click();
      await page.waitForFunction(
        (old) =>
          document.querySelector("article.fund,tbody tr")?.textContent !==
            old &&
          document.querySelectorAll("article.fund,tbody tr").length === 50,
        first[0],
      );
      check(
        new Set([...first, ...(await rows.allTextContents())]).size === 100,
        "duplicate",
      );
      await metrics(stage, start);
      stage = "search";
      start = performance.now();
      await page.getByLabel("搜索基金").fill("000001");
      await page.waitForFunction(
        () =>
          document.querySelectorAll("article.fund,tbody tr").length === 1 &&
          document
            .querySelector("article.fund,tbody tr")
            ?.textContent.includes("000001"),
      );
      await metrics(stage, start);
      stage = "detail";
      start = performance.now();
      await Promise.all([
        page.waitForResponse(
          (r) => r.url().endsWith("/funds/000001") && r.ok(),
        ),
        rows.first().locator("button.name").click(),
      ]);
      await page
        .getByRole("dialog")
        .getByText("2026-01-02", { exact: true })
        .first()
        .waitFor();
      await metrics(stage, start);
      await page.keyboard.press("Escape");
      stage = "login";
      start = performance.now();
      await btn("用户中心").click();
      await page.locator("input[name=email]").fill(input.email);
      await page.locator("input[name=password]").fill(input.password);
      await btn("登录").click();
      await btn("我的账户").waitFor();
      await metrics(stage, start);
      stage = "watch add";
      start = performance.now();
      await page.getByLabel("加入自选 甲合成").click();
      await page.getByLabel("取消自选 甲合成").waitFor();
      await metrics(stage, start);
      stage = "restore";
      await page.reload();
      await btn("我的账户").waitFor();
      await page.getByLabel("取消自选 甲合成").waitFor();
      const second = await ctx.newPage();
      await second.goto(url.origin);
      await second.getByText("同意并进入").click();
      await second.getByText("我的账户").waitFor();
      await second.getByRole("link", { name: "我的自选" }).click();
      await second.getByLabel("取消自选 甲合成").waitFor();
      stage = "account controls";
      await btn("我的账户").click();
      if (isolated) {
        await btn("公式管理").waitFor();
        await btn("行情提醒").waitFor();
        await page.locator("summary").filter({ hasText: "个人资料" }).waitFor();
        await page.getByText("修改密码", { exact: true }).waitFor();
        check(
          (await page.locator("input[type=file]").count()) === 0,
          "avatars disabled",
        );
        stage = "accounts and rules";
        const statuses = await page.evaluate(async () => {
          const me = await (await fetch("/api/v1/auth/me")).json();
          const submit = async (
            path: string,
            method = "GET",
            data?: unknown,
          ) => {
            const reply = await fetch("/api/v1/" + path, {
              method,
              headers: {
                "X-JKC-Session": me.data.session_id,
                ...(data ? { "Content-Type": "application/json" } : {}),
              },
              body: data ? JSON.stringify(data) : undefined,
            });
            return { status: reply.status, data: (await reply.json()).data };
          };
          const profile = await submit("auth/me", "PUT", {
            nickname: "合成昵称",
          });
          const f = await submit("formulas", "POST", {
            name: "sample",
            expression: "close/nav-1",
          });
          const v = await submit(
            "formulas/" + f.data?.id + "?version=1",
            "PUT",
            { expression: "nav" },
          );
          const a = await submit("alerts", "POST", {
            name: "sample",
            fund_code: "000001",
            condition: {
              op: "and",
              conditions: [{ field: "premium_rate", op: ">", value: 5 }],
            },
          });
          const list = await submit("watchlist");
          const codes = [
            profile.status,
            f.status,
            v.status,
            a.status,
            list.status,
          ];
          if (a.data?.id)
            codes.push((await submit("alerts/" + a.data.id, "DELETE")).status);
          if (f.data?.id)
            codes.push(
              (await submit("formulas/" + f.data.id, "DELETE")).status,
            );
          return {
            codes,
            ok:
              list.data?.length === 1 &&
              v.data?.version === 2 &&
              profile.data?.nickname === "合成昵称",
          };
        });
        check(
          statuses.codes.length === 7 &&
            statuses.codes.every((n) => n === 200) &&
            statuses.ok,
          "split status " + statuses.codes.join(","),
        );
        console.log(
          "PASS profile, favorites, versioned formula, alerts across isolated instances",
        );
      } else await page.getByText(/当前提供基础账号服务/).waitFor();
      stage = "logout";
      const exit = page.waitForResponse((r) =>
        r.url().endsWith("/auth/logout"),
      );
      await btn("退出登录").click();
      const status = (await exit).status();
      check(status === 200 && revoked === 1, "logout " + status);
      await second.getByText("用户中心", { exact: true }).waitFor();
      for (const tab of [page, second]) {
        const denied = tab.waitForResponse((r) => r.url().endsWith("/auth/me"));
        await tab.reload();
        check((await denied).status() === 401, "revoked");
      }
      check(
        !(await ctx.cookies()).some((c) => c.name === "__Host-jkc") && !invalid,
        "session isolation",
      );
      console.log(
        "PASS Chrome HTTPS workerd Rust PG",
        isolated ? "NGINX accounts/modules/market" : "2176",
        "session, watch, dual-tab logout",
      );
      stage = "hot";
      if (process.argv.includes("--bench")) await bench(page);
      check(!invalid, "unexpected network");
    } finally {
      await browser?.close();
      await mf.dispose();
    }
  };
  if (isolated) {
    stage = "split bootstrap";
    const { split } = await import("./split.ts");
    await split(
      work,
      process.argv[idx + 1],
      process.argv[idx + 2],
      input,
      exercise,
    );
  } else {
    await database(async (db, connection) => {
      await db.query(`
 insert into fund_info(code,name,fund_type,market)
 select lpad(i::text,6,'0'),'样本'||i,'指数','SH' from generate_series(108,2176)i;
 insert into fund_daily(code,trade_date,close,nav,nav_date,premium_rate,volume,amount,turnover_rate)
 select code,'2026-01-05',1,1,'2026-01-05',0,100,10000,2 from fund_info where code>'000107';
 insert into fund_category select code,'LOF' from fund_info where code>'000107';
 refresh materialized view fund_snapshot;
 analyze;`);
      check(
        (await db.query("select count(*)::int as n from fund_snapshot")).rows[0]
          .n === 2176,
        "scale",
      );
      await server(connection, true, async ({ api, direct }) => {
        const session = (await api("auth/register", 200, "POST", input)).data;
        await api("auth/logout", 200, "POST", undefined, session);
        await exercise(direct);
        check(
          (await db.query("select count(*)::int n from jkc_identity.watchlist"))
            .rows[0].n === 1,
          "saved",
        );
      });
    });
  }
} catch (e) {
  process.exitCode = 1;
  console.log("FAIL chain", stage, e.name === "QaFailure" ? e.message : e.name);
} finally {
  rmSync(work, {
    recursive: true,
    force: true,
    maxRetries: 5,
    retryDelay: 250,
  });
}
async function bench(page) {
  const runs = await page.evaluate(async () => {
    const codes = Array.from({ length: 180 }, (_, i) =>
      String(i + 1).padStart(6, "0"),
    );
    const list =
      "funds?filter_mode=lof&size=50&sort=premium_rate&order=desc&page=";
    const plans = [
      list + "1",
      list + "2",
      list + "1&search=002176",
      "funds/000001",
      "funds/query",
    ];
    const groups = plans.map(() => ({
      ms: [] as number[],
      failed: 0,
      size: 0,
      upload: 0,
    }));
    for (let i = -3; i < 30; i++)
      for (const [k, path] of plans.entries()) {
        const payload =
          k === 4 ? JSON.stringify({ codes, page: 1, size: 50 }) : undefined;
        const start = performance.now();
        try {
          const r = await fetch("/api/v1/" + path, {
            cache: "no-store",
            credentials: "omit",
            ...(payload
              ? {
                  method: "POST",
                  body: payload,
                  headers: { "content-type": "application/json" },
                }
              : {}),
          });
          const raw = await r.arrayBuffer();
          const dt = performance.now() - start;
          const json = JSON.parse(new TextDecoder().decode(raw));
          if (
            !r.ok ||
            json.code !== 0 ||
            !(k === 3
              ? json.data.code === "000001"
              : k === 2
                ? json.data.length === 1 && json.data[0].code === "002176"
                : json.data.length === 50 &&
                  json.meta.total === (k === 4 ? 179 : 2174))
          )
            throw Error();
          if (i >= 0) {
            groups[k].ms.push(dt);
            groups[k].size += raw.byteLength;
            groups[k].upload += payload?.length ?? 0;
          }
        } catch {
          groups[k].failed++;
        }
      }
    return groups;
  });
  let errors = 0;
  for (const [i, g] of runs.entries()) {
    const sorted = g.ms.sort((a, b) => a - b);
    const percentile = (n: number) =>
      sorted[Math.ceil(n * sorted.length) - 1]?.toFixed(1);
    console.log("HOT", ["list", "next", "search", "detail", "favorites"][i], {
      n: sorted.length,
      p50: percentile(0.5),
      p95: percentile(0.95),
      bytes: Math.round(g.size / sorted.length),
      body: Math.round(g.upload / sorted.length),
      failed: g.failed,
    });
    errors += g.failed;
  }
  check(!errors, "benchmark validation");
}
