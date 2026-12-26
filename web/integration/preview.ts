// Synthetic browser data only. No fallback in the shipped app.
import { mkdir } from "node:fs/promises";
import { preview } from "vite";
import { chromium } from "@playwright/test";
const dir = "playwright-report/preview";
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
    name: "合成" + name + "LOF",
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
    volume: Math.round(1120000 / (i + 1)),
    change_amount: 0.016 / (i + 1),
    purchase_status: "open",
    is_suspended: false,
    avg_premium_3d: (price / nav - 1) * 100 * 0.9,
    ...(i >= 3
      ? {
          est_nav: nav * 1.001,
          est_premium_rate: (price / (nav * 1.001) - 1) * 100,
          est_nav_time: "2026-01-05T06:55:00Z",
        }
      : {}),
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

      if (url.pathname.endsWith("/auth/capabilities"))
        return route.fulfill({
          json: {
            code: 0,
            data: {
              mode: "identity",
              registration: false,
              recovery: false,
              avatars: false,
              management: false,
              rules: false,
            },
          },
        });
      if (url.pathname.endsWith("/auth/me"))
        return route.fulfill({ status: 401 });
      if (url.pathname.endsWith("/chart"))
        return route.fulfill({
          json: {
            code: 0,
            data: Array.from({ length: 30 }, (_, i) => {
              const date = new Date(
                Date.UTC(2025, 10, 24 + i + 2 * Math.floor(i / 5)),
              )
                .toISOString()
                .slice(0, 10);
              const price =
                1.28 +
                Math.sin(i * 0.56) * 0.018 +
                i * 0.002 +
                Math.cos(i * 1.4) * 0.006;
              const nav = 1.23 + Math.cos(i * 0.45) * 0.013 + i * 0.001;
              return {
                date,
                price,
                nav,
                nav_date: date,
                est_nav:
                  i === 12 ? null : nav + 0.012 + Math.sin(i * 0.65) * 0.008,
                est_nav_time: i === 12 ? null : date + "T06:55:00Z",
                on_exchange_shares: 1410 + i * 18 + Math.cos(i * 0.53) * 94,
                premium_rate: (price / nav - 1) * 100,
              };
            }),
          },
        });
      if (url.pathname.endsWith("/990001/profit"))
        return route.fulfill({
          json: {
            code: 0,
            data: {
              code: "990001",
              available: true,
              capital: 1000,
              amount: 57.99,
              rate: 5.799,
              breakdown: {
                premium_rate: Number(rows[0]!.premium_rate.toFixed(4)),
                purchase_fee_rate: 0.15,
                purchase_limit: null,
              },
            },
          },
        });
      if (url.pathname.endsWith("/990001"))
        return route.fulfill({
          json: {
            code: 0,
            data: {
              ...rows[0],
              profit_premium_rate: Number(rows[0]!.premium_rate.toFixed(4)),
              purchase_fee_rate: 0.15,
              redemption_fee_rate: 0.3,
            },
          },
        });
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
      page.screenshot({
        path: dir + "/05-v7-" + label + "-合成" + title + ".png",
      });
    await capture("行情");
    if (width === 1440 || width === 390) {
      await page.getByText("指标设置").click();
      await page.getByText("净值对照", { exact: true }).click();
      await page.getByLabel("预设名称").fill("净值与成交");
      await page.getByText("另存预设").click();
      await page.mouse.move(0, 0);
      await capture("指标设置");
      await page.getByText("应用指标").click();
      await page.getByLabel("取消自选 " + rows[0]!.name).waitFor();
      if (width === 390) await page.getByText("更多指标").first().click();
      await page.evaluate(() => window.scrollTo(0, 0));
      await page.mouse.move(0, 0);
      await capture("净值对照");
      if (width === 1440) {
        await page.locator(".name").first().click();
        await page.getByRole("img", { name: /价格范围/ }).waitFor();
        await capture("详情");
        await page.getByLabel("显示估算", { exact: true }).check();
        await page.getByRole("button", { name: "放大", exact: true }).click();
        await page.getByRole("slider").press("ArrowLeft");
        await page.getByRole("slider").blur();
        await page.mouse.move(0, 0);
        await page.waitForTimeout(220);
        await capture("价格对照");
        await page
          .locator(".plotModes")
          .getByText("折溢价", { exact: true })
          .click();
        await capture("折溢价");
        await page.locator(".plotModes").getByText("场内份额").click();
        await capture("场内份额");
        await page.getByText("还原").click();
        await page.getByText(/套利测算/).click();
        await page.getByText("按确认净值测算").click();
        await page.getByText(/预计差额/).waitFor();
        await page.getByLabel("本金（元）").fill("5000");
        await page.getByLabel("本金（元）").blur();
        await page
          .getByText(/本机测算/)
          .first()
          .waitFor();
        await page
          .getByRole("dialog")
          .evaluate((d) => (d.scrollTop = d.scrollHeight));
        await capture("收益测算");
        await page.keyboard.press("Escape");
      }
    }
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
      await page.getByLabel("显示估算", { exact: true }).check();
      await page.getByRole("button", { name: "放大", exact: true }).click();
      await page.getByRole("slider").press("ArrowLeft");
      await page.getByRole("slider").blur();
      await page.mouse.move(0, 0);
      await page.waitForTimeout(220);
      await capture("价格对照");
      await page
        .locator(".plotModes")
        .getByText("折溢价", { exact: true })
        .click();
      await capture("折溢价");
      await page.locator(".plotModes").getByText("场内份额").click();
      await capture("场内份额");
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
