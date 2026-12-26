// Local Pages smoke test. Run after npm run build, with a separate pinned tool installation.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { cpSync, mkdtempSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { chromium, expect, type Browser } from "@playwright/test";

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
const work = mkdtempSync(join(tmpdir(), "jkc-pages-"));
const compatibilityDate = "2026-03-01";
const dist = resolve("dist");
cpSync("functions", join(work, "functions"), { recursive: true });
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
const user = {
  id: "demo",
  email: "demo@example.invalid",
  nickname: "合成账号",
  role: "user",
  has_avatar: false,
};
const token = crypto.randomUUID().replaceAll("-", "").repeat(2);
const api = "https://api.jinkuaicha.com";
const fund = {
  code: "990001",
  name: "合成自选",
  price: 1.1,
  nav: 1,
  premium_rate: 10,
};
let active = false,
  saved = false,
  logouts = 0,
  failed = 0,
  reads = 0;
const ok = (data: unknown) => Reply.json({ code: 0, data });
async function simulate(r: Request) {
  const url = new URL(r.url);
  if (
    url.origin !== api ||
    r.headers.has("cookie") ||
    r.headers.has("x-jkc-session")
  ) {
    failed++;
    return new Reply(null, { status: 500 });
  }
  const path = url.pathname.slice(8);
  if (path === "health")
    return new Reply("<html>not JSON</html>", {
      headers: { "content-type": "text/html" },
    });
  if (path === "funds" || path === "funds/query") {
    if (
      path === "funds/query" &&
      (r.method !== "POST" ||
        url.search ||
        (await r.json()).codes?.[0] !== fund.code)
    )
      failed++;
    return Reply.json({
      code: 0,
      data: [fund],
      meta: {
        total: 1,
        kpi: {
          premium_count: 1,
          discount_count: 0,
          flat_count: 0,
          avg_premium_rate: 10,
        },
      },
    });
  }
  if (path === "auth/login") {
    active = true;
    return ok({
      user,
      token,
      expires_at: new Date(Date.now() + 600000).toISOString(),
    });
  }
  if (!active || r.headers.get("authorization") !== "Bearer " + token)
    return Reply.json({ code: 401 }, { status: 401 });
  if (path === "auth/me") {
    reads++;
    return ok(user);
  }
  if (path === "settings")
    return ok({
      dark_mode: "light",
      default_page: "lof",
      page_size: 50,
      show_suspended: false,
      columns_config: null,
    });
  if (path === "watchlist" && r.method === "POST") {
    saved = (await r.json()).fund_code === fund.code;
    return ok({ added: saved, fund_code: fund.code });
  }
  if (path === "watchlist") return ok(saved ? [{ fund_code: fund.code }] : []);
  if (path === "watchlist/" + fund.code && r.method === "DELETE") {
    saved = false;
    return ok({ deleted: true });
  }
  if (path === "auth/logout") {
    if (r.method !== "POST" || (await r.arrayBuffer()).byteLength !== 0)
      failed++;
    active = false;
    logouts++;
    return ok({ logged_out: true });
  }
  return Reply.json({ code: 404 }, { status: 404 });
}

async function staticFile(req: Request) {
  const path = new URL(req.url).pathname;
  if (path.startsWith("/api/")) failed++;
  const file = path === "/" ? "index.html" : path.slice(1);
  if (
    !/^(index\.html|assets\/[\w-]+\.(css|js)|brand\.png|manifest\.webmanifest)$/.test(
      file,
    )
  )
    return new Reply(null, { status: 404 });
  return new Reply(readFileSync(join(dist, file)), {
    headers: {
      "content-type": file.endsWith(".js")
        ? "text/javascript"
        : file.endsWith(".css")
          ? "text/css"
          : file.endsWith(".png")
            ? "image/png"
            : "text/html",
    },
  });
}
// Force all subrequests into the in-process synthetic handler. No external upstream.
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
    bindings: { JKC_API_ORIGIN: api },
    outboundService: simulate,
    serviceBindings: { ASSETS: staticFile },
  }),
);
let browser: Browser | undefined;
try {
  const url: URL = await mf.ready;
  assert.equal(url.hostname, "127.0.0.1");
  assert.equal(url.protocol, "https:");
  browser = await chromium.launch({ channel: "chrome" });
  const ctx = await browser.newContext({
    serviceWorkers: "block",
    ignoreHTTPSErrors: true,
  });
  ctx.setDefaultTimeout(12000);
  await ctx.route("**/*", async (route) => {
    const req = route.request();
    if (new URL(req.url()).origin !== url.origin) {
      failed++;
      return route.abort();
    }
    if ((await req.allHeaders()).authorization) failed++;
    return route.continue();
  });
  const page = await ctx.newPage();
  await page.goto(url.origin);
  await page.getByText("同意并进入").click();
  await page.getByText("用户中心").click();
  await page.getByLabel("邮箱", { exact: true }).fill(user.email);
  await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
  await page.getByRole("button", { name: "登录", exact: true }).click();
  await page.getByText("我的账户").waitFor();
  await page.getByLabel("加入自选 " + fund.name).click();
  await page.getByLabel("取消自选 " + fund.name).waitFor();
  assert.ok(saved);
  await page.reload();
  await page.getByText("我的账户").waitFor();
  await page.getByLabel("取消自选 " + fund.name).waitFor();
  assert.ok(reads > 0);
  assert.ok(
    await page.evaluate(
      () =>
        !document.cookie &&
        !JSON.stringify([localStorage, sessionStorage]).includes(
          "demo@example.invalid",
        ),
    ),
  );
  const second = await ctx.newPage();
  await second.goto(url.origin);
  await second.getByText("同意并进入").click();
  await second.getByText("我的账户").waitFor();
  await second.getByRole("link", { name: "我的自选" }).click();
  await second.getByRole("heading", { name: "云端自选" }).waitFor();
  await second.getByLabel("取消自选 " + fund.name).click();
  await expect.poll(() => saved).toBe(false);
  const checks = await page.evaluate(async () => {
    const data = await (await fetch("/api/v1/auth/me")).json();
    const headers = { "X-JKC-Session": data.data.session_id };
    const wrong = await fetch("/api/v1/auth/logout", {
      method: "POST",
      headers,
      body: "not-json",
    });
    const other = await fetch("/api/v1/auth/login", {
      method: "POST",
      body: "wrong",
    });
    const html = await fetch("/api/v1/health");
    const unknown = await fetch("/api/v1/unknown");
    return [
      wrong.status,
      other.status,
      html.status,
      unknown.status,
      unknown.headers.get("cache-control")?.includes("no-store"),
      html.headers.get("content-type")?.includes("application/json"),
    ];
  });
  assert.deepEqual(checks, [415, 415, 502, 404, true, true]);
  assert.ok(active && logouts === 0);
  await page.getByText("我的账户").click();
  const end = page.waitForResponse((r) => r.url().endsWith("/auth/logout"));
  await page.getByText("退出登录").click();
  assert.equal((await end).status(), 200);
  const verify = page.waitForResponse((r) => r.url().endsWith("/auth/me"));
  await page.reload();
  assert.equal((await verify).status(), 401);
  await page.getByText("用户中心", { exact: true }).waitFor();
  await second.getByText("用户中心", { exact: true }).waitFor();
  await second.getByRole("heading", { name: "本机自选" }).waitFor();
  const verifySecond = second.waitForResponse((r) =>
    r.url().endsWith("/auth/me"),
  );
  await second.reload();
  assert.equal((await verifySecond).status(), 401);
  assert.ok(!(await ctx.cookies()).some((c) => c.name === "__Host-jkc"));
  assert.ok(!active);
  assert.equal(logouts, 1);
  assert.equal(failed, 0);
  console.log(
    "PASS /api/* only, workerd HTTPS, login, reload, watchlist, MIME, empty logout, immediate refresh and second tab",
  );
} finally {
  await browser?.close();
  await mf.dispose();
}
