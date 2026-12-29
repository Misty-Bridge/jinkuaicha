import { chromium } from "@playwright/test";
import { createServer } from "node:http";
import { createRequire } from "node:module";
import { readFile, mkdir } from "node:fs/promises";
import { join, resolve } from "node:path";
import assert from "node:assert/strict";
const require = createRequire(import.meta.url);
const site = resolve(process.argv[2] || "daily/demo/dist"),
  shots = resolve(process.argv[3]);
await mkdir(shots, { recursive: true });
const router = createServer(async (req, res) => {
  try {
    if (!req.url.match(/^\/style\/(assets\/[A-Za-z0-9_-]+\.(js|css))?$/))
      throw new Error();
    const name = req.url.slice(7) || "index.html";
    const value = await readFile(join(site, name));
    res.writeHead(200, {
      "content-type": name.endsWith(".js")
        ? "application/javascript"
        : name.endsWith(".css")
          ? "text/css"
          : "text/html; charset=utf-8",
      "cache-control": "no-store",
    });
    res.end(value);
  } catch {
    res.writeHead(404);
    res.end();
  }
});
await new Promise((r) => router.listen(0, "127.0.0.1", r));
const origin = "http://127.0.0.1:" + router.address().port;
let browser;
try {
  browser = await chromium.launch({
    channel: "chrome",
    headless: true,
    args: ["--disable-background-networking"],
  });
  for (const width of [1440, 390, 320, 430, 768]) {
    const page = await browser.newPage({
      viewport: { width, height: 970 },
      hasTouch: width < 500,
    });
    await page.addInitScript(() => {
      window.cspEvents = [];
      document.addEventListener("securitypolicyviolation", (e) => {
        window.cspEvents.push([e.effectiveDirective, e.blockedURI]);
      });
    });
    const resources = [],
      errors = [],
      denied = [];
    await page.route("**/*", async (route) => {
      const url = new URL(route.request().url());
      if (
        url.origin !== origin ||
        !url.pathname.startsWith("/style/") ||
        url.search ||
        url.pathname.includes("api/")
      ) {
        denied.push(url.href);
        return route.abort();
      }
      resources.push(url.pathname);
      return route.continue();
    });
    page.on("pageerror", (e) => errors.push(e.message));
    page.setDefaultTimeout(4000);
    await page.goto(origin + "/style/");
    await page.getByRole("heading", { name: "持仓风格与估值" }).waitFor();
    assert.equal(resources.length, 3);
    assert.ok((await page.locator("body").textContent()).includes("合成案例"));
    assert.ok(
      (await page.locator(".account").textContent()).includes("未核对"),
    );
    assert.ok(
      (
        await page.getByRole("table", { name: "分方向核对" }).textContent()
      ).includes("错误"),
    );
    const fits = async () => {
      const bad = await page.evaluate(() =>
        Array.from(
          document.querySelectorAll(
            "html, main, section, .fit div, p, td, th, header, h1, h2, h3, .toolbar, button, a",
          ),
        )
          .filter((el) => el.clientWidth && el.scrollWidth > el.clientWidth + 1)
          .map((el) => [
            el.tagName,
            el.className,
            el.scrollWidth,
            el.clientWidth,
          ]),
      );
      assert.deepEqual(bad, []);
    };
    const take = async (name, fullPage = false) =>
      page.screenshot({
        path: join(shots, name + "-" + width + ".png"),
        fullPage,
      });
    const summary = page.locator(".summary");
    await fits();
    const ticks = (await page.locator(".ytick").allTextContents()).map(Number);
    assert.equal(ticks.length, 3);
    assert.equal(ticks[2], 0);
    assert.equal(ticks[0], 2 * ticks[1]);
    const displayed = await page.locator(".ytick").first().boundingBox();
    assert.ok(displayed.height > 10);
    assert.ok(await page.locator(".yunit").isVisible());
    await take("home");
    if (width === 1440 || width === 390) await take("study", true);
    await page.context().setOffline(true);
    for (const [label, nav, side] of [
      ["只答方向", "暂不估算", "估算溢价"],
      ["只估净值", "历史误差参考区间", "暂不判断"],
      ["平价附近", "历史误差参考区间", "暂不判断"],
      ["报价过期", "历史误差参考区间", "暂不判断"],
      ["历史不足", "暂不估算", "暂不判断"],
      ["估算折价", "历史误差参考区间", "估算折价"],
      ["估算溢价", "历史误差参考区间", "估算溢价"],
    ]) {
      const btn = page.getByRole("button", { name: label, exact: true });
      if (width < 500) await btn.tap();
      else await btn.click();
      await page.locator(".summary", { hasText: nav }).waitFor();
      const outcome = await summary.textContent();
      assert.ok(outcome.includes(side));
      assert.equal(
        outcome.includes("估算折溢价"),
        ["估算折价", "估算溢价"].includes(label),
      );
      await fits();
      if (label === "只答方向" && width === 390) await take("direction-only");
      if (label === "只估净值" && width === 390) await take("point-only");
      if (label === "历史不足") {
        assert.ok(
          !(await page.locator("body").textContent()).includes("每根柱"),
        );
        assert.ok(
          !(
            await page.getByRole("table", { name: "分方向核对" }).textContent()
          ).includes("%"),
        );
      }
    }
    for (let i = 0; i < 12; i++) {
      const box = page.getByRole("textbox");
      await box.fill(String(940000 + i));
      await box.press("Enter");
      await page.locator(".summary", { hasText: String(940000 + i) }).waitFor();
      await fits();
    }
    await page.getByRole("link", { name: "查看历史检验" }).click();
    assert.equal(new URL(page.url()).hash, "#evidence");
    assert.ok((await page.locator("#evidence").textContent()).includes("1.37"));
    assert.deepEqual(errors, []);
    assert.deepEqual(denied, []);
    assert.equal(resources.length, 3);
    assert.deepEqual(
      await page.evaluate(() => [
        localStorage.length,
        sessionStorage.length,
        document.cookie,
      ]),
      [0, 0, ""],
    );
    assert.deepEqual(await page.evaluate(() => window.cspEvents), []);
    const axe = await readFile(require.resolve("axe-core/axe.min.js"), "utf8");
    await page.evaluate(axe);
    const failures = await page.evaluate(async () =>
      (
        await window.axe.run({
          runOnly: { type: "tag", values: ["wcag2a", "wcag2aa", "wcag21aa"] },
        })
      ).violations.map((v) => [v.id, v.nodes.map((n) => n.target)]),
    );
    assert.deepEqual(failures, []);
    console.log(
      width,
      "three assets, no network API, 12 cases, 7 shortcuts, offline toggles and axe PASS",
    );
    await page.close();
  }
} finally {
  await browser?.close();
  await new Promise((r) => router.close(r));
}
