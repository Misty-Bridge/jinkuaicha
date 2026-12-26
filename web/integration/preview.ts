// Synthetic browser data only. No fallback in the shipped app.
import { mkdir } from "node:fs/promises";
import { preview } from "vite";
import { chromium } from "@playwright/test";
const dir = "../../项目交接/预览";
await mkdir(dir, { recursive: true });
const rows = [
  "海外科技",
  "全球能源",
  "亚洲消费",
  "中小成长",
  "黄金主题",
  "科技创新",
  "先进制造",
  "医药精选",
  "价值成长",
  "稳健债券",
  "红利精选",
  "绿色能源",
].map((name, i) => {
  const nav = [
    1.256, 1.031, 1.618, 0.923, 1.85, 0.861, 1.223, 1.087, 1.19, 1.023, 1.196,
    0.735,
  ][i]!;
  const price = +(
    nav *
    (1 +
      [6.47, 4.86, 3.11, 2.17, 1.56, 0.73, 0.16, 0, -0.36, -0.97, -1.18, -1.65][
        i
      ]! /
        100)
  ).toFixed(3);
  return {
    code: String(990001 + i),
    name: "模拟" + name + "LOF",
    fund_type: i < 3 ? "QDII" : "指数型-股票",
    market: i % 2 ? "SH" : "SZ",
    price,
    nav,
    trade_date: "2026-01-05",
    nav_date: i < 3 ? "2026-01-02" : "2026-01-05",
    premium_rate: (price / nav - 1) * 100,
    change_pct: [
      1.37, -0.81, 2.1, 0.58, -0.71, 0, 1.57, -0.25, 0.36, 1.31, -0.42, 0,
    ][i]!,
    amount: 158203408 / (i + 1.2),
    turnover_rate: 12.35 / (i + 0.7),
  };
});
const meta = {
  total: rows.length,
  data_type: "closing",
  latest_trading_date: "2026-01-05",
  data_timestamp: "2026-01-05T07:15:00Z",
  kpi: {
    premium_count: 7,
    discount_count: 4,
    flat_count: 1,
    avg_premium_rate:
      rows.reduce((sum, r) => sum + r.premium_rate, 0) / rows.length,
  },
};
const web = await preview({
  preview: { host: "127.0.0.1", port: 15206, strictPort: true },
});
const browser = await chromium.launch({ channel: "chrome" });
try {
  for (const [width, height, label] of [
    [1440, 1024, "桌面"],
    [390, 844, "手机390"],
    [320, 800, "手机320"],
    [430, 900, "手机430"],
  ] as const) {
    const page = await browser.newPage({
      viewport: { width, height },
      serviceWorkers: "block",
      isMobile: width < 500,
      hasTouch: width < 500,
      deviceScaleFactor: width < 500 ? 2 : 1,
    });
    await page.route("**/*", (route) => {
      const url = new URL(route.request().url());
      if (url.origin !== "http://127.0.0.1:15206") return route.abort();

      if (url.pathname.endsWith("/chart"))
        return route.fulfill({
          json: {
            code: 0,
            data: rows.map((_, i) => ({
              date: "2025-12-" + String(10 + i),
              price: 1.28 + Math.sin(i) * 0.02 + i * 0.005,
            })),
          },
        });
      if (url.pathname.endsWith("/990001"))
        return route.fulfill({ json: { code: 0, data: rows[0] } });
      if (url.pathname.startsWith("/api/"))
        return route.fulfill({ json: { code: 0, data: rows, meta } });
      return route.continue();
    });
    await page.addInitScript(() =>
      localStorage.setItem(
        "lof_favorites",
        JSON.stringify(["990001", "990005"]),
      ),
    );
    await page.goto("http://127.0.0.1:15206");
    await page.getByText("同意并进入").click();
    await page.getByLabel("取消自选 " + rows[0]!.name).waitFor();
    if ((await page.evaluate(() => window.scrollY)) !== 0)
      throw new Error("Unexpected initial scroll");
    await page.mouse.move(0, 0);
    await page.evaluate(() => document.fonts.ready);
    const capture = (title: string) =>
      page.screenshot({ path: dir + "/05-v4-" + label + "-" + title + ".png" });
    await capture("合成行情");
    if (width === 390) {
      await page.getByLabel("切换深色模式").click();
      await capture("深色");
      await page.getByText("用户中心").click();
      await capture("登录");
      await page.keyboard.press("Escape");
      await page.getByLabel("切换浅色模式").click();
      await page.getByText("筛选", { exact: true }).click();
      await capture("筛选");
      await page.getByText("筛选", { exact: true }).click();
      await page.locator(".name").first().click();
      await page.getByRole("img", { name: /价格范围/ }).waitFor();
      await capture("详情");
      await page.keyboard.press("Escape");
      await page.route("**/funds?**", (r) =>
        r.fulfill({ json: { code: 0, data: [], meta: { total: 0 } } }),
      );
      await page.getByLabel("搜索基金").fill("空");
      await page.getByText(/没有符合/).waitFor();
      await capture("空态");
      await page.route("**/funds?**", (r) =>
        r.fulfill({
          status: 200,
          contentType: "text/html",
          body: "<html></html>",
        }),
      );
      await page.getByText("清除筛选").click();
      await page.getByRole("alert").waitFor();
      await capture("异常");
    }
    await page.close();
  }
} finally {
  await web.close();
  await browser.close();
}
