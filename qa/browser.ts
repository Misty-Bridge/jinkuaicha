import { build } from "../web/node_modules/vite/dist/node/index.js";
import { chromium } from "../web/node_modules/playwright/index.mjs";
import { resolve } from "node:path";
import { check, origin } from "./local.ts";

import { createServer } from "node:http";
import { once } from "node:events";
import { readFileSync } from "node:fs";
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
const row = {
  code: "000001",
  name: "甲合成",
  market: "SH",
  price: 1.1,
  nav: 1,
  nav_date: "2026-01-02",
  trade_date: "2026-01-05",
  premium_rate: 10,
  est_nav: 1.05,
  est_premium_rate: 4.76,
  est_nav_time: "2026-01-05T07:10:00Z",
};
const meta = {
  total: 101,
  data_timestamp: "2026-01-05T08:00:00Z",
  latest_trading_date: "2026-01-05",
  kpi: {
    premium_count: 1,
    discount_count: 1,
    flat_count: 99,
    avg_premium_rate: 0,
  },
};
const browser = await chromium.launch({
  channel: "msedge",
  headless: true,
  args: [
    "--disable-background-networking",
    "--proxy-server=http://127.0.0.1:1",
    "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1",
  ],
});
let failed = 0;
const upgrade = process.argv.includes("--upgrade");
const early = process.argv.includes("--early");
try {
  if (process.argv.includes("--closing")) {
    await closingChecks();
  } else if (upgrade || process.argv.includes("--origin")) {
    const assets = await bundle();
    for (const width of [390, 1366]) await sameOrigin(assets, width);
  } else if (process.argv.includes("--live")) {
    await database(async (db, url) =>
      server(url, true, async (s) => {
        const assets = await bundle();
        await live(browser, assets, 1366, s, db);
        await live(browser, assets, 390, s, db);
      }),
    );
  } else {
    const assets = await bundle();
    for (const width of [1366, 390]) {
      const ctx = await browser.newContext({
        viewport: { width, height: 844 },
        isMobile: width < 500,
        hasTouch: width < 500,
        serviceWorkers: "block",
        timezoneId: "Asia/Shanghai",
      });
      const p = await ctx.newPage();
      p.setDefaultTimeout(20000);
      let html = false,
        stage = "entry",
        unexpected = 0;
      const queries = [];
      p.on("pageerror", () => unexpected++);
      await ctx.route("**/*", async (r) => {
        const u = new URL(r.request().url());
        const path = u.pathname === "/" ? "/index.html" : u.pathname;
        if (u.origin === origin && assets.has(path))
          return r.fulfill({
            contentType: path.endsWith(".js")
              ? "text/javascript"
              : path.endsWith(".css")
                ? "text/css"
                : "text/html",
            body: assets.get(path),
          });
        if(u.origin===origin&&path==="/api/v1/auth/capabilities")return r.fulfill({status:503,json:{code:503}});
        if (u.origin === origin && path === "/api/v1/auth/me")
          return r.fulfill({ status: 401, json: { code: 401 } });
        if (u.origin !== origin || path !== "/api/v1/funds") {
          if (r.request().resourceType() === "fetch") unexpected++;
          return r.abort();
        }
        const headers = {
          "access-control-allow-origin": origin,
          "cache-control": "no-store",
        };
        queries.push(u.searchParams);
        if (html)
          return r.fulfill({
            headers,
            contentType: "text/html",
            body: "<!doctype html><p>offline</p>",
          });
        const search = u.searchParams.get("search");
        const data = search
          ? [{ ...row, code: "000107", name: "末页合成" }]
          : [
              row,
              {
                code: "000002",
                name: "乙合成",
                nav: null,
                premium_rate: null,
              },
            ];
        return r.fulfill({
          headers,
          json: {
            code: 0,
            message: "success",
            data,
            meta: search ? { ...meta, total: 1 } : meta,
          },
        });
      });
      try {
        await p.addInitScript(() => {
          localStorage.setItem("lof_favorites", '["000001"]');
          localStorage.setItem(
            "jkc_fundsMeta:lof",
            JSON.stringify({ d: { last_fetch: "2001-01-01" } }),
          );
        });
        if (early) {
          const start = Date.now();
          await p.clock.install({ time: new Date(start) });
          await p.clock.pauseAt(new Date(start + 5000));
        }
        await p.goto(origin + "/?api=https%3A%2F%2Fother.invalid#/lof");
        if (early) {
          stage = "early pagination";
          await p
            .getByText("同意并进入", { exact: true })
            .dispatchEvent("click");
          await p.locator(".pager").waitFor({ state: "attached" });
          const second = p.waitForResponse(
            (r) => new URL(r.url()).searchParams.get("page") === "2",
          );
          await p.getByLabel("下一页").dispatchEvent("click");
          await second;
          await p.clock.runFor(500);
          await p.waitForTimeout(300);
          const order = queries.map((q) => q.get("page"));
          console.log("EARLY", width, order.join(" -> "));
          check(
            order.at(-1) === "2" && (await p.getByLabel("上一页").isEnabled()),
            "unexpected return to page one",
          );
          console.log("PASS early", width);
          continue;
        }
        await p.getByText("同意并进入", { exact: true }).click();
        stage = "list";
        await p.getByText("+10.00%", { exact: true }).first().waitFor();
        check(queries[0].get("size") === "50", "size");
        const y = await p.evaluate(() => window.scrollY);
        check(y === 0, "entry scroll");
        check(
          await p.evaluate(
            () => document.documentElement.scrollWidth <= innerWidth + 1,
          ),
          "overflow",
        );
        check((await p.locator(".kpi").innerText()).includes("99"), "KPI");
        check(
          !(await p.locator("body").innerText()).includes("2001-01-01"),
          "stale landing",
        );
        await p.getByLabel("取消自选 甲合成").first().waitFor();
        stage = "estimated";
        await p.getByLabel("净值口径").selectOption("est");
        await p.getByText("+4.76%", { exact: true }).first().waitFor();
        check(
          (
            await p.locator("article.fund, tbody tr").first().innerText()
          ).includes("15:10"),
          "estimated time",
        );
        stage = "search";
        await p.getByLabel("搜索基金").fill("000107");
        await p.getByText("末页合成", { exact: false }).first().waitFor();
        check(queries.at(-1).get("search") === "000107", "server search");
        stage = "HTML 200";
        html = true;
        await p.getByRole("button", { name: "刷新", exact: true }).click();
        await p
          .getByRole("alert")
          .filter({ hasText: /格式异常|响应异常|格式错误/ })
          .waitFor();
        check(!unexpected, "unexpected request or runtime error");
        console.log("PASS", "same-origin stub", width);
      } catch (e) {
        failed++;
        console.log(
          "FAIL",
          "same-origin stub",
          width,
          stage,
          e.name === "QaFailure" ? e.message : e.name,
        );
      } finally {
        await ctx.close();
      }
    }
  }
} finally {
  await browser.close();
}
process.exitCode = failed ? 1 : 0;
import { randomUUID, createHash } from "node:crypto";
import { database, server } from "./local.ts";
import { pages } from "./pages.ts";

async function live(browser, assets, width, { api, direct }, db) {
  const ctx = await browser.newContext({
    viewport: { width, height: 844 },
    isMobile: width < 500,
    hasTouch: width < 500,
    serviceWorkers: "block",
    timezoneId: "Asia/Shanghai",
  });
  const page = await ctx.newPage();
  page.setDefaultTimeout(25000);
  let stage = "open",
    errors = 0;
  page.on("pageerror", () => errors++);
  let restoreDown = false;
  let postOnly = 0;
  const proxy = pages(direct);
  await ctx.route("**/*", async (r) => {
    const req = r.request(),
      u = new URL(req.url());
    const file = u.pathname === "/" ? "/index.html" : u.pathname;
    if (u.origin === origin && assets.has(file))
      return r.fulfill({
        contentType: file.endsWith(".js")
          ? "text/javascript"
          : file.endsWith(".css")
            ? "text/css"
            : "text/html",
        body: assets.get(file),
      });
    if (u.origin !== origin || !file.startsWith("/api/v1/")) {
      if (req.resourceType() === "fetch") errors++;
      return r.abort();
    }
    const headers = new Headers();
    for (const key of [
      "authorization",
      "content-type",
      "accept",
      "x-jkc-session",
      "cookie",
      "origin",
      "sec-fetch-site",
    ]) {
      const value = await req.headerValue(key);
      if (value) headers.set(key, value);
    }

    if (file === "/api/v1/funds/query") {
      if (
        req.method() !== "POST" ||
        u.search ||
        req.postDataJSON().codes?.length !== 107
      )
        errors++;
      postOnly++;
    }
    if (u.searchParams.has("codes")) errors++;
    const path = file + u.search;
    if (file === "/api/v1/auth/me" && restoreDown)
      return r.abort("internetdisconnected");
    const init = {
      method: req.method(),
      headers,
      body: req.postData() ?? undefined,
    };
    const res = await proxy(new Request(origin + path, init));
    await r.fulfill({
      status: res.status,
      headers: Object.fromEntries(res.headers),
      body: Buffer.from(await res.arrayBuffer()),
    });
  });
  try {
    const button = (name) => page.getByRole("button", { name, exact: true });
    await page.goto(origin + "/#/lof");
    await button("同意并进入").click();
    stage = "page 1";
    // Regular navigation after initial search debounce. The early-click case runs separately.
    await page.waitForTimeout(350);
    const rows = page.locator(width < 500 ? "article.fund" : "tbody tr");
    await rows.nth(49).waitFor({ state: "attached" });
    check((await page.locator(".kpi").innerText()).includes("104"), "full KPI");
    const initial = await page.evaluate(() => ({
      scroll: window.scrollY,
      top: Math.round(
        document
          .querySelector("article.fund, tbody tr")!
          .getBoundingClientRect().top,
      ),
      cards: document.querySelectorAll("article.fund").length,
    }));
    console.log("ENTRY", width, initial);
    check(
      initial.scroll === 0 && initial.top >= 0 && initial.top < 844,
      "entry position",
    );
    stage = "page 2";
    const first = await rows.allTextContents();
    await button("下一页").click();
    await page.waitForFunction(
      (old) =>
        document.querySelector("article.fund, tbody tr")?.textContent !== old &&
        document.querySelectorAll("article.fund, tbody tr").length === 50,
      first[0],
    );
    const second = await rows.allTextContents();
    check(new Set(first.concat(second)).size === 100, "duplicate page");
    stage = "search";
    await page.getByLabel("搜索基金").fill("000001");
    await page.waitForFunction(
      () => document.querySelectorAll("article.fund, tbody tr").length === 1,
    );
    stage = "guest POST";
    await page.evaluate(() => {
      localStorage.setItem(
        "lof_favorites",
        JSON.stringify(
          Array.from({ length: 107 }, (_, i) => String(i + 1).padStart(6, "0")),
        ),
      );
      location.hash = "#/favorites";
    });
    await page.reload();
    await rows.nth(49).waitFor({ state: "attached" });
    await page.getByLabel("搜索基金").fill("000107");
    await page.waitForFunction(
      () =>
        document.querySelectorAll("article.fund, tbody tr").length === 1 &&
        document
          .querySelector("article.fund, tbody tr")
          ?.textContent.includes("000107"),
    );
    check(postOnly >= 2, "favorites collection POST");
    await page.evaluate(() => {
      localStorage.removeItem("lof_favorites");
      location.hash = "#/lof";
    });
    await page.reload();
    await rows.nth(49).waitFor({ state: "attached" });
    const login = async (n) => {
      const input = {
        email: "web" + n + "@example.invalid",
        password: randomUUID(),
      };
      const session = (await api("auth/register", 200, "POST", input)).data;
      await api("auth/logout", 200, "POST", undefined, session);
      await button("用户中心").click();
      await page.locator("input[name=email]").fill(input.email);
      await page.locator("input[name=password]").fill(input.password);
      await button("登录").click();
      await button("我的账户").waitFor();
      return session.user.id;
    };
    stage = "login A";
    await login(width + "a");
    stage = "add";
    await button("加入自选 甲合成").click();
    await button("取消自选 甲合成").waitFor();
    stage = "restore A";
    await page.reload();
    await button("我的账户").waitFor();
    await button("取消自选 甲合成").waitFor();
    check(
      !(await page.evaluate(() => document.cookie.includes("__Host-jkc"))),
      "HttpOnly visibility",
    );
    stage = "transient restore failure";
    restoreDown = true;
    await page.reload();
    await button("用户中心").waitFor();
    await button("加入自选 甲合成").waitFor();
    restoreDown = false;
    await page.evaluate(() => dispatchEvent(new Event("online")));
    await button("我的账户").waitFor();
    await button("取消自选 甲合成").waitFor();
    stage = "logout";
    await button("我的账户").click();
    await page.getByText(/当前提供基础账号服务/).waitFor();
    check((await page.locator('input[type=file],input[name=nickname]').count())===0,"identity-only UI");
    await button("退出登录").click();
    await button("用户中心").waitFor();
    await page.reload();
    await button("用户中心").waitFor();
    check(
      !(await ctx.cookies()).some((c) => c.name === "__Host-jkc"),
      "logout cookie",
    );
    stage = "login B";
    const id = await login(width + "b");
    await button("加入自选 甲合成").waitFor();
    stage = "disabled B";
    await db.query(
      "update jkc_identity.accounts set state='banned' where id=$1",
      [id],
    );
    const denial = page.waitForResponse(
      (r) => r.url().endsWith("/auth/me") && r.status() === 401,
    );
    await page.reload();
    await denial;
    await button("用户中心").waitFor();
    await button("加入自选 甲合成").waitFor();
    check(!(await button("我的账户").isVisible()), "disabled session");
    check(!errors, "runtime error");
    console.log("PASS live", "Pages", width);
  } catch (e) {
    failed++;
    console.log(
      "FAIL live",
      width,
      stage,
      e.name === "QaFailure" ? e.message : e.name,
    );
  } finally {
    await ctx.close();
  }
}
async function sameOrigin(
  assets: Awaited<ReturnType<typeof bundle>>,
  width: number,
) {
  const ctx = await browser.newContext({
    viewport: { width, height: 844 },
    isMobile: width === 390,
    hasTouch: width === 390,
    serviceWorkers: "allow",
  });
  const page = await ctx.newPage();
  page.setDefaultTimeout(15000);
  let oldWorker = upgrade;
  let stage = "startup",
    mode = "ok",
    watch = false,
    external = 0,
    errors = 0,
    avatarReads = 0,
    avatarWrites = 0,
    quotes = 0;
  const user = {
    id: randomUUID(),
    email: "origin@example.invalid",
    nickname: "合成用户",
    has_avatar: true,
  };
  const token = randomUUID().replaceAll("-", "").repeat(2);
  const png = Buffer.from(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=",
    "base64",
  );
  const proxy = pages(async (path, init) => {
    const key = new URL(path, origin).pathname.slice("/api/v1/".length);
    const ok = (data: unknown) =>
      Response.json({ code: 0, message: "success", data });
    if (key === "funds") {
      quotes++;
      if (mode === "html")
        return new Response("<html>fallback</html>", {
          headers: { "Content-Type": "text/html" },
        });
      if (mode === "down") throw Error("offline");
      return Response.json({
        code: 0,
        message: "success",
        data: [row],
        meta: {
          ...meta,
          total: 1,
          kpi: { ...meta.kpi, flat_count: 0, discount_count: 0 },
        },
      });
    }
    if (key === "auth/login")
      return ok({
        user,
        token,
        expires_at: new Date(Date.now() + 3600000).toISOString(),
      });
    if (new Headers(init.headers).get("authorization") !== "Bearer " + token) {
      errors++;
      return Response.json({ code: 401 }, { status: 401 });
    }
    if (key === "auth/me") return ok(user);
    if (key === "auth/logout") return ok({ logged_out: true });
    if (key === "settings")
      return ok({
        dark_mode: "light",
        default_page: "lof",
        page_size: 50,
        show_suspended: true,
        columns_config: null,
      });
    if (key === "watchlist") {
      if (init.method === "POST") {
        watch = true;
        return ok({ fund_code: row.code, added: true });
      }
      return ok(watch ? [{ fund_code: row.code }] : []);
    }
    if (key === "auth/avatar") {
      if (init.method === "PUT") {
        const bytes = Buffer.from(await new Response(init.body).arrayBuffer());
        if (!bytes.equals(png)) errors++;
        avatarWrites++;
        return ok({ has_avatar: true });
      }
      avatarReads++;
      return new Response(png, { headers: { "Content-Type": "image/png" } });
    }
    errors++;
    return Response.json({ code: 404 }, { status: 404 });
  },undefined,"accounts","avatars");
  const local = createServer(async (req, res) => {
    try {
      const u = new URL(req.url!, site);
      if (u.origin !== site) {
        external++;
        res.writeHead(403).end();
        return;
      }
      if (upgrade && u.pathname === "/seed.html") {
        res
          .writeHead(200, { "content-type": "text/html" })
          .end("<!doctype html><title>local migration</title>");
        return;
      }
      if (oldWorker && u.pathname === "/sw.js") {
        res
          .writeHead(200, {
            "content-type": "text/javascript",
            "cache-control": "no-store",
          })
          .end(
            "self.addEventListener('activate', e=>e.waitUntil(self.clients.claim()));",
          );
        return;
      }
      if (u.pathname.startsWith("/api/")) {
        const chunks: Buffer[] = [];
        for await (const data of req) chunks.push(data);
        const headers = new Headers();
        for (const name of [
          "authorization",
          "content-type",
          "content-length",
          "accept",
          "x-jkc-session",
          "cookie",
          "origin",
          "sec-fetch-site",
        ]) {
          const val = req.headers[name];
          if (typeof val === "string") headers.set(name, val);
        }
        // Loopback HTTP is a trustworthy context. Model the TLS boundary at Pages.
        if (headers.get("origin") === site) headers.set("origin", origin);
        const response = await proxy(
          new Request(origin + u.pathname + u.search, {
            method: req.method,
            headers,
            // workerd may represent an empty POST as a readable stream.
            body:
              chunks.length || req.method === "POST"
                ? Buffer.concat(chunks)
                : undefined,
          }),
        );
        if (!response.headers.get("cache-control")?.includes("no-store"))
          errors++;
        res
          .writeHead(response.status, Object.fromEntries(response.headers))
          .end(Buffer.from(await response.arrayBuffer()));
        return;
      }
      const path = u.pathname === "/" ? "/index.html" : u.pathname;
      const type = path.endsWith(".js")
        ? "text/javascript"
        : path.endsWith(".css")
          ? "text/css"
          : path.endsWith(".png")
            ? "image/png"
            : path.endsWith("webmanifest")
              ? "application/manifest+json"
              : "text/html";
      const data =
        assets.get(path) ??
        (["/brand.png", "/brand-512.png", "/manifest.webmanifest"].includes(
          path,
        )
          ? readFileSync("../web/public" + path)
          : undefined);
      if (!data) {
        res.writeHead(404).end();
        return;
      }
      res.writeHead(200, { "content-type": type }).end(data);
    } catch {
      errors++;
      res.writeHead(500).end();
    }
  }).listen(0, "127.0.0.1");
  await once(local, "listening");
  const addr = local.address();
  if (!addr || typeof addr === "string") throw Error();
  const site = "http://127.0.0.1:" + addr.port;
  ctx.on("request", (req) => {
    const u = new URL(req.url());
    if (
      ["http:", "https:", "ws:", "wss:"].includes(u.protocol) &&
      u.origin !== site
    )
      external++;
  });
  page.on("pageerror", () => errors++);
  const button = (name: string) =>
    page.getByRole("button", { name, exact: true });
  try {
    if (upgrade) {
      stage = "legacy install";
      await page.goto(site + "/seed.html");
      await page.evaluate(async () => {
        await navigator.serviceWorker.register("/sw.js", {
          scope: "/",
          updateViaCache: "none",
        });
        await navigator.serviceWorker.ready;
        await (
          await caches.open("jkc-pwa-v1")
        ).put("/", new Response("legacy"));
        await (
          await caches.open("qa-unrelated")
        ).put("/safe", new Response("keep"));
        localStorage.setItem("lof_favorites", JSON.stringify(["000107"]));
      });
      await page.waitForFunction(() => !!navigator.serviceWorker.controller);
      oldWorker = false;
      stage = "upgrade handover";
      await page.goto(site + "/#/lof");
      // A promise returned by a polling predicate is not proof of activation.
      // Explicitly trigger the browser's update check, then observe the actual cache.
      const refreshed = await page.evaluate(async()=>{
        await (await navigator.serviceWorker.ready).update();
        for(let i=0;i<100;i++){
          const names=await caches.keys();
          if(names.includes("jkc-web-static-v2") && !names.includes("jkc-pwa-v1"))return true;
          await new Promise(resolve=>setTimeout(resolve,100));
        }
        return false;
      });
      check(refreshed,"cache transition");
      await page.goto("about:blank");
      await page.goto(site + "/#/lof");
      await page.getByRole("button", { name: "同意并进入" }).click();
      await page.getByText("+10.00%", { exact: true }).first().waitFor();
      stage = "legacy cleanup";
      const status = await page.evaluate(async () => ({
        old: (await caches.keys()).includes("jkc-pwa-v1"),
        current: (await caches.keys()).includes("jkc-web-static-v2"),
        unrelated: !!(await (await caches.open("qa-unrelated")).match("/safe")),
        favorites: JSON.parse(
          localStorage.getItem("lof_favorites") ?? "[]",
        ).includes("000107"),
      }));
      console.log("PWA migration", width, status);
      check(
        !status.old &&
          status.current &&
          status.unrelated &&
          status.favorites &&
          !errors &&
          !external,
        "migration",
      );
      return;
    }
    stage = "navigation";
    await page.goto(site + "/#/lof");
    stage = "agreement";
    await button("同意并进入").click();
    stage = "quotes";
    await page.getByText("+10.00%", { exact: true }).first().waitFor();
    stage = "worker";
    await page.waitForFunction(() => !!navigator.serviceWorker.controller);
    await page.reload();
    await page.getByText("+10.00%", { exact: true }).first().waitFor();
    check(quotes >= 2, "refresh must hit upstream");
    stage = "auth";
    await button("用户中心").click();
    await page.locator("input[name=email]").fill(user.email);
    await page.locator("input[name=password]").fill(randomUUID());
    await button("登录").click();
    await button("我的账户").waitFor();
    await button("加入自选 甲合成").click();
    await button("取消自选 甲合成").waitFor();
    check(watch, "watchlist");
    const during = await page.evaluate(() =>
      JSON.stringify([localStorage, sessionStorage]),
    );
    check(
      ![token, user.email, user.id].some((x) => during.includes(x)),
      "session persisted before logout",
    );
    stage = "refresh under worker";
    await page.reload();
    await button("我的账户").waitFor();
    await button("取消自选 甲合成").waitFor();
    stage = "avatar";
    await button("我的账户").click();
    const details=page.locator("details").filter({hasText:"个人资料"}).first();
    if(await details.count() && !await details.evaluate(d=>d.hasAttribute("open")))await details.locator("summary").first().click();
    await page.getByAltText("我的头像").waitFor();
    await page.locator("input[type=file]").setInputFiles({
      name: "sample.png",
      mimeType: "image/png",
      buffer: png,
    });
    await page.getByText("头像已更新").waitFor();
    check(avatarReads > 0 && avatarWrites === 1, "PNG");
    await button("退出登录").click();
    await button("用户中心").waitFor();
    check(
      !(await ctx.cookies()).some((c) => c.name === "__Host-jkc"),
      "logout cookie",
    );
    stage = "cache";
    const state = await page.evaluate(async () => {
      const names = await caches.keys();
      const entries = (
        await Promise.all(names.map(async (n) => (await caches.open(n)).keys()))
      ).flat();
      return {
        count: entries.length,
        api: entries.some(
          (r) =>
            new URL(r.url).pathname.startsWith("/api/") ||
            r.headers.has("authorization"),
        ),
        stored: JSON.stringify([localStorage, sessionStorage]),
      };
    });
    check(
      state.count > 0 &&
        !state.api &&
        ![token, user.email, user.id].some((x) => state.stored.includes(x)),
      "identity cache",
    );
    stage = "proxy offline";
    mode = "down";
    await button("刷新").click();
    await page
      .getByRole("alert")
      .filter({ hasText: /过期|不可用|失败/ })
      .first()
      .waitFor();
    stage = "HTML on cold reload";
    mode = "html";
    await page.reload();
    await page.getByRole("alert").first().waitFor();
    check(
      (await page.locator("article.fund,tbody tr").count()) === 0,
      "false quote",
    );
    check(
      errors === 0 && external === 0,
      "unexpected request or runtime error",
    );
    console.log("PASS same-origin SW", width, {
      external,
      avatarReads,
      avatarWrites,
      staticEntries: state.count,
    });
  } catch (e) {
    failed++;
    console.log(
      "FAIL same-origin SW",
      width,
      stage,
      e.name === "QaFailure" ? e.message : e.name,
      {
        external,
        errors,
        quotes,
        code: e.message?.match(/net::ERR_[A-Z_]+/)?.[0],
      },
    );
  } finally {
    await ctx.close();
    local.closeAllConnections();
    local.close();
  }
}
async function closingChecks() {
  const date = "2026-01-05";
  const sample = {
    code: "000001",
    name: "合成收盘",
    market: "SH",
    fund_type: null,
    trade_date: date,
    nav_date: date,
    price: 1.1,
    nav: 1,
    premium_rate: 10,
    avg_premium_3d: null,
    amount: 5000,
    volume: 20,
    change_pct: null,
    turnover_rate: null,
    is_suspended: false,
    can_purchase: true,
    state: "current",
  };
  const rows = [
    sample,
    {
      ...sample,
      code: "000002",
      name: "历史",
      trade_date: "2026-01-02",
      nav_date: "2026-01-02",
      state: "stale",
    },
    {
      ...sample,
      code: "000003",
      name: "资料缺失",
      state: "missing",
      premium_rate: null,
      nav: null,
    },
    { ...sample, code: "000004", is_suspended: true },
    { ...sample, code: "000005", can_purchase: false },
  ];
  const bytes = JSON.stringify({
    version: "jkc-closing-v1",
    source: "local_closing",
    generated_at: date + "T08:00:00Z",
    expected_close: date,
    expires_at: "2026-01-09T07:00:00Z",
    lof: rows,
    etf: [sample],
  });
  const assets = await bundle(createHash("sha256").update(bytes).digest("hex"));
  for (const width of [390, 1366]) {
    const ctx = await browser.newContext({
      viewport: { width, height: 844 },
      isMobile: width === 390,
      serviceWorkers: "block",
    });
    const p = await ctx.newPage();
    p.setDefaultTimeout(15000);
    let mode = "valid",
      requests = 0,
      bad = 0;
    await p.clock.setFixedTime(new Date(date + "T09:00:00Z"));
    await ctx.route("**/*", async (route) => {
      const req = route.request(),
        url = new URL(req.url());
      const path = url.pathname === "/" ? "/index.html" : url.pathname;
      if (url.origin !== origin) {
        bad++;
        return route.abort();
      }
      if (assets.has(path))
        return route.fulfill({
          body: assets.get(path),
          contentType: path.endsWith(".js")
            ? "text/javascript"
            : path.endsWith(".css")
              ? "text/css"
              : "text/html",
        });
      if (path === "/api/v1/auth/me")
        return route.fulfill({ status: 401, json: { code: 401 } });
      if (path === "/api/v1/funds") {
        if (mode === "recover")
          return route.fulfill({
            json: { code: 0, data: [row], meta: { ...meta, total: 1 } },
          });
        return route.fulfill({
          status: mode === "private" ? 403 : 503,
          json: { code: 503 },
        });
      }
      if (path === "/snapshots/closing.json") {
        requests++;
        if (
          url.search ||
          (await req.headerValue("authorization")) ||
          (await req.headerValue("cookie"))
        )
          bad++;
        if (mode === "offline") return route.abort("internetdisconnected");
        return route.fulfill({
          contentType: "application/json",
          body: mode === "mismatch" ? bytes + " " : bytes,
        });
      }
      return route.abort();
    });
    try {
      await p.goto(origin + "/#/lof");
      await p.getByText("同意并进入", { exact: true }).click();
      await p.locator(".backup").waitFor();
      const rows = p.locator("article.fund,tbody tr");
      check(
        (await rows.count()) === 1 &&
          (await p.getByLabel("净值口径").isDisabled()),
        "closing qualification",
      );
      mode = "offline";
      await p.reload();
      await p.locator(".backup").waitFor();
      mode = "mismatch";
      await p.reload();
      await p.getByRole("alert").filter({ hasText: /校验/ }).first().waitFor();
      check((await rows.count()) === 0, "stale cache reused after mismatch");
      mode = "private";
      const before = requests;
      await p.reload();
      await p.getByRole("alert").first().waitFor();
      check(
        before === requests && (await rows.count()) === 0,
        "fallback after 403",
      );
      mode = "expired";
      await p.clock.setFixedTime(new Date("2026-01-09T07:00:00Z"));
      await p.reload();
      await p.getByRole("alert").filter({ hasText: /过期/ }).first().waitFor();
      check((await rows.count()) === 0, "expired artifact");
      mode = "recover";
      await p
        .getByRole("button", { name: "重试", exact: true })
        .first()
        .click();
      await rows.first().waitFor();
      check(!bad && !(await p.locator(".backup").count()), "online recovery");
      console.log("PASS closing", width);
    } catch (e) {
      failed++;
      console.log(
        "FAIL closing",
        width,
        mode,
        requests,
        bad,
        e.name === "QaFailure" ? e.message : e.name,
      );
    } finally {
      await ctx.close();
    }
  }
}
