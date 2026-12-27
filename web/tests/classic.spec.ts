import { expect, test, type Page } from "@playwright/test";
import { existsSync } from "node:fs";
import { resolve, sep } from "node:path";

const site = "https://www.jinkuaicha.com";
const api = "https://api.jinkuaicha.com";
const dist = resolve("dist");
const row = (code: string, name: string) => ({
  code,
  name,
  market: "SH",
  fund_type: code.startsWith("51") ? "ETF" : "LOF",
  trade_date: "2026-06-12",
  nav_date: "2026-06-12",
  price: 1.1,
  close: 1.1,
  nav: 1,
  premium_rate: 10,
  amount: 20000000,
  volume: 100000,
  turnover_rate: 2,
  change_pct: 1,
  purchase_status: "open",
  is_suspended: false,
  can_purchase: true,
  est_nav: 9876.543,
  est_premium_rate: 7654.321,
});

async function fixture(page: Page) {
  const state = {
    lists: [] as string[],
    details: [] as string[],
    unexpected: [] as string[],
    name: "合成松林LOF",
    fault: false,
  };
  page.on("pageerror", (e) => state.unexpected.push(e.name));
  await page.context().route("**/*", async (route) => {
    const req = route.request();
    const url = new URL(req.url());
    const path = url.pathname;
    if (req.method() === "GET" && url.origin === site) {
      const file = resolve(dist, path === "/" ? "index.html" : path.slice(1));
      if (file.startsWith(dist + sep) && existsSync(file))
        return route.fulfill({ path: file });
    }
    if (req.method() === "GET" && url.origin === api) {
      const headers = { "access-control-allow-origin": site };
      const lof = [row("501001", state.name), row("501002", "合成清泉LOF")];
      const etf = [row("510001", "合成山岳ETF")];
      const mode = url.searchParams.get("filter_mode");
      if (path === "/api/v1/funds" && (mode === "lof" || mode === "etf")) {
        state.lists.push(mode);
        const size = mode === "lof" ? 600 : 2400;
        const data = mode === "lof" ? lof : etf;
        if (
          url.searchParams.get("size") !== String(size) ||
          url.searchParams.get("page") !== "1"
        )
          state.unexpected.push("pagination");
        return route.fulfill({
          headers,
          json: {
            code: 0,
            data,
            meta: {
              page: 1,
              size,
              total: data.length + (state.fault ? 1 : 0),
              total_pages: 1,
              latest_trading_date: "2026-06-12",
              data_timestamp: "2026-06-12T15:00:00+08:00",
              realtime_available: false,
            },
          },
        });
      }
      if (path === "/api/v1/funds/501001") {
        state.details.push("501001");
        return route.fulfill({ headers, json: { code: 0, data: lof[0] } });
      }
      if (
        path === "/api/v1/funds/501001/chart" ||
        path === "/api/v1/funds/501001/holdings"
      )
        return route.fulfill({
          headers,
          json: {
            code: 0,
            data: path.endsWith("chart") ? [] : { holdings: [] },
          },
        });
    }
    state.unexpected.push(url.origin + path);
    await route.abort();
  });
  await page.goto(site + "/");
  const welcome = page.locator("dialog.welcome-overlay");
  await expect(welcome).toBeVisible();
  await expect(
    welcome.locator(".welcome-modal .welcome-section").first(),
  ).toBeVisible();
  await welcome.locator(".welcome-agree").click();
  await expect(welcome).not.toBeVisible();
  await expect(page.locator("#view-landing .entry-item")).toHaveCount(3);
  expect(state.lists).toEqual([]);
  return state;
}

async function enter(page: Page, mode: string) {
  await page
    .locator('#view-landing .entry-list a[href="#/' + mode + '"]')
    .click();
  await expect(page).toHaveURL(site + "/#/" + mode);
  await expect(page.locator("#view-data .toolbar")).toBeVisible();
}
async function back(page: Page) {
  await page.locator("#view-data .spa-nav-back").click();
  await expect(page).toHaveURL(site + "/#/");
  await expect(page.locator("#view-landing .hero")).toBeVisible();
}
const names = (page: Page) =>
  page.locator("#view-data :is(button.name,button.mc-name):visible");

// Only register against the explicit public build. The normal suite retains its original count.
if (process.env.JKC_PUBLIC_MARKET === "1") {
  test("经典首页不取行情，原版入口和布局", async ({ page, isMobile }) => {
    const state = await fixture(page);
    const home = page.locator("#view-landing");
    await expect(home.locator(".header h1")).toHaveText("金快查");
    await expect(home.locator(".brand-icon")).toBeVisible();
    await expect(home.locator(".header")).toHaveCSS(
      "background-image",
      /linear-gradient/,
    );
    await expect(home.locator(".user-center-link")).toHaveAccessibleName(
      /用户中心/,
    );
    await home.locator(".user-center-link").click();
    const account = page.getByRole("dialog", { name: "用户中心" });
    await expect(
      account.getByRole("link", { name: /前往旧版/ }),
    ).toHaveAttribute("href", "/classic");
    await page.keyboard.press("Escape");
    await expect(account).not.toBeVisible();
    await expect(home.locator(".hero .hl-line")).toHaveCount(2);
    await expect(home.locator(".entry-title")).toHaveText([
      "LOF基金",
      "ETF基金",
      "基金收藏",
    ]);
    await expect(home.locator(".footer")).toBeVisible();
    expect(
      await page.evaluate(
        () => document.documentElement.scrollWidth <= innerWidth + 1,
      ),
    ).toBe(true);
    await expect(page.locator("iframe,script[src*='/js/app.js']")).toHaveCount(
      0,
    );
    expect(state.lists).toEqual([]);
    for (const mode of ["etf", "lof"]) {
      await enter(page, mode);
      await expect(names(page)).toHaveCount(mode === "etf" ? 1 : 2);
      await expect(
        page
          .locator(
            isMobile
              ? "#mobileCardList .mobile-card"
              : "table.fund-table tbody tr",
          )
          .first(),
      ).toBeVisible();
      await expect(page.locator("#view-data")).not.toContainText(/9876|7654/);
      await back(page);
    }
    expect(state.lists).toEqual(["etf", "lof"]);
    expect(state.unexpected).toEqual([]);
  });

  test("本机搜索、自选及键盘关闭详情", async ({ page }) => {
    const state = await fixture(page);
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(2);
    await page.locator("#searchInput").fill("松林");
    await expect(names(page)).toHaveCount(1);
    await expect(names(page)).toContainText(state.name);
    expect(state.lists).toEqual(["lof"]);
    await page.getByRole("button", { name: "加入自选 " + state.name }).click();
    await expect(
      page.getByRole("button", { name: "取消自选 " + state.name }),
    ).toBeVisible();
    await names(page).click();
    const detail = page.getByRole("dialog", { name: state.name });
    await expect(detail).toBeVisible();
    await expect.poll(() => state.details).toContain("501001");
    await expect(detail).not.toContainText(/9876|7654/);
    await page.keyboard.press("Escape");
    await expect(detail).not.toBeVisible();
    await back(page);
    await enter(page, "favorites");
    await expect(names(page)).toHaveCount(1);
    await expect(names(page)).toContainText(state.name);
    await page.reload();
    await expect(names(page)).toHaveCount(1);
    await expect(names(page)).toContainText(state.name);
    await back(page);
    expect(state.unexpected).toEqual([]);
  });

  test("刷新使行情缓存失效，拒收残缺批次后可以恢复", async ({ page }) => {
    const state = await fixture(page);
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(2);
    state.name = "合成更新LOF";
    const refresh = page.getByRole("button", { name: /刷新/ }).first();
    await refresh.click();
    await expect(names(page)).toContainText([state.name]);
    state.name = "合成残缺LOF";
    state.fault = true;
    await refresh.click();
    await expect(
      page.getByRole("button", { name: "重试", exact: true }),
    ).toBeVisible();
    await expect(page.locator("#view-data")).not.toContainText(state.name);
    state.name = "合成恢复LOF";
    state.fault = false;
    await page.getByRole("button", { name: "重试", exact: true }).click();
    await expect(names(page)).toContainText([state.name]);
    expect(state.lists.length).toBeGreaterThanOrEqual(4);
    expect(state.unexpected).toEqual([]);
  });
}
