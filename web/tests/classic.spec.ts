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
    shrink: false,
    etfError: false,
    extra: 0,
    lofError: false,
    hold: undefined as Promise<void> | undefined,
    finished: 0,
    holdingsError: false,
    overrides: [] as Record<string, unknown>[],
    meta: {} as Record<string, unknown>,
    holdings: [] as Record<string, unknown>[],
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
      const lof = [row("501001", state.name), row("501002", "合成清泉LOF")].map(
        (f, i) => ({ ...f, ...state.overrides[i] }),
      );
      for (let i = 0; i < state.extra; i++)
        lof.push(row(String(501100 + i), "合成" + i));
      const etf = [row("510001", "合成山岳ETF")];
      const mode = url.searchParams.get("filter_mode");
      if (path === "/api/v1/funds" && (mode === "lof" || mode === "etf")) {
        state.lists.push(mode);
        if (
          (mode === "etf" && state.etfError) ||
          (mode === "lof" && state.lofError)
        )
          return route.fulfill({ headers, status: 503, json: {} });
        const size = mode === "lof" ? 600 : 2400;
        const data =
          mode === "lof" ? (state.shrink ? lof.slice(0, 1) : lof) : etf;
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
              ...state.meta,
            },
          },
        });
      }
      if (path === "/api/v1/funds/501001") {
        state.details.push("501001");
        if (state.hold) await state.hold;
        try {
          await route.fulfill({ headers, json: { code: 0, data: lof[0] } });
        } finally {
          state.finished++;
        }
        return;
      }
      if (path.endsWith("/holdings") && state.holdingsError)
        return route.fulfill({ headers, status: 503, json: {} });
      if (
        path === "/api/v1/funds/501001/chart" ||
        path === "/api/v1/funds/501001/holdings"
      )
        return route.fulfill({
          headers,
          json: {
            code: 0,
            data: path.endsWith("chart")
              ? []
              : {
                  code: "501001",
                  quarter: "2026Q1",
                  holdings: state.holdings,
                  no_holdings_reason: "持仓覆盖较低",
                },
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
  const refresh = async (page: Page) => {
    await page.locator(".btn-manual-refresh").click();
    await expect(page.locator(".btn-manual-refresh")).toBeEnabled();
  };
  async function beforeOpen(page: Page) {
    await page.clock.install({ time: new Date("2026-06-12T09:28:00+08:00") });
    await page.clock.pauseAt(new Date("2026-06-12T09:29:00+08:00"));
    return fixture(page);
  }
  const premium = (page: Page) =>
    page
      .locator("dialog[open] dt")
      .filter({ hasText: "确认折溢价" })
      .locator("+ dd");
  const step = async (page: Page, minutes = 5) =>
    page.clock.fastForward(minutes * 60000);

  for (const offset of [20, 45]) {
    test(
      "开盘后首访立即取数，稳定错峰 " + offset + " 秒，分页与恢复去重",
      async ({ page }) => {
        // Boundaries of the random offset, in a disposable browser only.
        await page.addInitScript(
          (value) => {
            Math.random = () => value;
          },
          offset === 20 ? 0 : 0.99999,
        );
        await page.clock.install({
          time: new Date("2026-06-12T09:29:00+08:00"),
        });
        await page.clock.pauseAt(new Date("2026-06-12T09:30:01+08:00"));
        const s = await fixture(page);
        s.extra = 20;
        await enter(page, "lof");
        await expect(names(page)).toHaveCount(20);
        expect(s.lists).toHaveLength(1);
        await page.locator("#nextPageBtn").click();
        await expect(names(page)).toHaveCount(2);
        await page.locator("#prevPageBtn").click();
        await expect(names(page)).toHaveCount(20);
        await page.clock.fastForward(11000);
        s.name = "合成开盘新批";
        const wake = () =>
          page.evaluate(() => {
            document.dispatchEvent(new Event("visibilitychange"));
            window.dispatchEvent(new Event("pageshow"));
          });
        await page.clock.fastForward((offset - 12) * 1000 - 1);
        await wake();
        await expect(names(page).first()).not.toHaveText(s.name);
        expect(s.lists).toHaveLength(1);
        await page.clock.fastForward(1);
        await expect(names(page).first()).toContainText(s.name);
        await wake();
        await refresh(page);
        expect(s.lists).toHaveLength(2);
        await page.clock.fastForward(299999);
        expect(s.lists).toHaveLength(2);
        await page.clock.fastForward(1);
        await expect.poll(() => s.lists.length).toBe(3);
        await expect(page.locator(".btn-manual-refresh")).toBeEnabled();
        await page.evaluate(() => {
          Object.defineProperty(document, "hidden", {
            value: true,
            configurable: true,
          });
          Object.defineProperty(navigator, "onLine", {
            value: false,
            configurable: true,
          });
          window.dispatchEvent(new Event("offline"));
        });
        await page.clock.fastForward(300000);
        expect(s.lists).toHaveLength(3);
        await page.evaluate(() => {
          Reflect.deleteProperty(document, "hidden");
          Reflect.deleteProperty(navigator, "onLine");
          window.dispatchEvent(new Event("online"));
          document.dispatchEvent(new Event("visibilitychange"));
          window.dispatchEvent(
            new PageTransitionEvent("pageshow", { persisted: true }),
          );
        });
        await expect.poll(() => s.lists.length).toBe(4);
        await expect(page.locator(".btn-manual-refresh")).toBeEnabled();
        await page.clock.fastForward(2000);
        await refresh(page);
        expect(s.lists).toHaveLength(5);
        // Manual refresh cannot change the original phase.
        await page.clock.fastForward(297999);
        expect(s.lists).toHaveLength(5);
        await page.clock.fastForward(1);
        await expect.poll(() => s.lists.length).toBe(6);
        expect(s.unexpected).toEqual([]);
      },
    );
  }

  test("同秒手动和恢复先到，错峰时刻不重复取数", async ({ page }) => {
    await page.addInitScript(() => {
      Math.random = () => 0.5;
    });
    const s = await beforeOpen(page);
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(2);
    // Offset 32.500s. Force a fresh request at 32.000s, half a second earlier.
    await page.clock.fastForward(92_000);
    s.name = "手动新批";
    await refresh(page);
    await expect(names(page).first()).toContainText(s.name);
    await page.clock.fastForward(500);
    await page.clock.fastForward(299_500);
    expect(s.lists).toHaveLength(2);
    s.name = "恢复新批";
    await page.evaluate(() => {
      window.dispatchEvent(
        new PageTransitionEvent("pagehide", { persisted: true }),
      );
      window.dispatchEvent(
        new PageTransitionEvent("pageshow", { persisted: true }),
      );
    });
    await expect(names(page).first()).toContainText(s.name);
    await page.clock.fastForward(500);
    await page.clock.fastForward(299_999);
    expect(s.lists).toHaveLength(3);
    await page.clock.fastForward(1);
    await expect.poll(() => s.lists.length).toBe(4);
    expect(s.unexpected).toEqual([]);
  });
  test("跨开盘仅补一次，跌出首页、停牌、转旧及恢复跟随整板", async ({
    page,
  }) => {
    const s = await beforeOpen(page);
    s.extra = 20;
    await enter(page, "lof");
    await names(page).filter({ hasText: s.name }).click();
    await expect(premium(page)).toHaveText("+10.00%");
    await step(page, 1);
    await expect(premium(page)).toHaveText("+10.00%");
    await page.clock.fastForward(12_000);
    s.overrides = [{ price: 1.03, premium_rate: 3 }];
    await page.clock.fastForward(7_999);
    expect(s.lists).toHaveLength(1);
    await page.clock.fastForward(26_001);
    await expect(premium(page)).toHaveText("+3.00%");
    await page.evaluate(() =>
      document.dispatchEvent(new Event("visibilitychange")),
    );
    await step(page, 4);
    expect(s.lists).toHaveLength(2);
    await expect(names(page).filter({ hasText: s.name })).toHaveCount(0);
    s.overrides = [{ is_suspended: true }];
    await step(page, 1);
    await expect(page.locator("dialog[open]")).toContainText("停牌");
    await expect(premium(page)).toHaveText("—");
    s.overrides = [{ price_date: "2026-06-11", nav_date: "2026-06-11" }];
    await step(page);
    await expect(page.locator("dialog[open]")).toContainText("旧价");
    await expect(premium(page)).toHaveText("—");
    s.overrides = [{ price: null }];
    await step(page);
    await expect(page.locator("dialog[open]")).toContainText("缺价格或净值");
    await expect(premium(page)).toHaveText("—");
    s.overrides = [{ code: "501099" }];
    await step(page);
    await expect(page.locator("dialog[open]")).toContainText("本批次未找到");
    await expect(premium(page)).toHaveText("—");
    s.overrides = [{ price: 1.24, premium_rate: 24 }];
    await step(page);
    await expect(premium(page)).toHaveText("+24.00%");
    s.overrides = [{ price: 1.25, premium_rate: 25, can_purchase: false }];
    await step(page);
    await expect(premium(page)).toHaveText("+25.00%");
    await expect(page.locator("dialog[open]")).toContainText("暂停申购");
    await expect(names(page).filter({ hasText: s.name })).toHaveCount(0);
    expect(s.lists).toHaveLength(8);
    expect(s.unexpected).toEqual([]);
  });
  test("详情迟到不得覆盖新批，拒收缺来源后清溢价，恢复再显示", async ({
    page,
  }) => {
    const s = await beforeOpen(page);
    let release!: () => void;
    s.hold = new Promise<void>((r) => {
      release = r;
    });
    s.meta = { source_time: "2026-06-12T09:28:00+08:00" };
    await enter(page, "lof");
    await names(page).first().click();
    await expect.poll(() => s.details.length).toBe(1);
    s.hold = undefined;
    s.overrides = [{ price: 1.17, premium_rate: 17 }];
    s.meta = { source_time: "2026-06-12T09:30:00+08:00" };
    await step(page);
    await expect(premium(page)).toHaveText("+17.00%");
    await expect.poll(() => s.details.length).toBe(2);
    release();
    await expect.poll(() => s.finished).toBe(2);
    await expect(premium(page)).toHaveText("+17.00%");
    s.meta = {};
    await step(page);
    await expect(page.locator("dialog[open]")).toContainText(
      "请勿将旧价视为当期报价",
    );
    await expect(premium(page)).toHaveText("—");
    s.meta = { source_time: "2026-06-12T09:40:00+08:00" };
    s.overrides = [{ price: 1.19, premium_rate: 19 }];
    await step(page);
    await expect(premium(page)).toHaveText("+19.00%");
    expect(s.unexpected).toEqual([]);
  });
  test("自选详情仅在所选板块失效时清空，双板中断后可恢复", async ({ page }) => {
    const s = await beforeOpen(page);
    await enter(page, "lof");
    await page.getByRole("button", { name: "加入自选 " + s.name }).click();
    await back(page);
    await enter(page, "favorites");
    await names(page).first().click();
    s.etfError = true;
    s.overrides = [{ price: 1.18, premium_rate: 18 }];
    await step(page);
    await expect(premium(page)).toHaveText("+18.00%");
    s.etfError = false;
    s.lofError = true;
    await step(page);
    await expect(page.locator("dialog[open]")).toContainText(
      "所属板块暂不可用",
    );
    await expect(premium(page)).toHaveText("—");
    s.etfError = true;
    await step(page);
    await expect(page.locator("dialog[open] [role=alert]")).toBeVisible();
    await expect(premium(page)).toHaveText("—");
    s.etfError = s.lofError = false;
    s.overrides = [{ price: 1.21, premium_rate: 21 }];
    await step(page);
    await expect(premium(page)).toHaveText("+21.00%");
    expect(s.unexpected).toEqual([]);
  });
  test("新旧日期、过期、错方向与零折溢价分开", async ({ page }) => {
    const s = await fixture(page);
    s.overrides = [
      {
        trade_date: "2026-06-01",
        price_date: "2026-06-12",
        nav_date: "2026-06-10",
        is_suspended: null,
        status_unknown: true,
        can_purchase: null,
        price: 1,
        premium_rate: 0,
      },
      { trade_date: "2026-06-10", nav_date: "2026-06-10" },
    ];
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(1);
    const board = page.locator("#view-data");
    await expect(board).toContainText("净值披露滞后");
    await expect(board).toContainText("0.00%");
    await expect(board).toContainText("2026-06-10");
    await names(page).first().click();
    const dialog = page.locator("dialog[open]");
    await expect(dialog).toContainText("场内状态未知");
    await expect(dialog).toContainText("申购状态未知");
    await expect(dialog).toContainText("赎回状态未知");
    await expect(dialog).not.toContainText(
      /已开市|可买入|未停牌|开放申购|开放赎回/,
    );
    await page.keyboard.press("Escape");
    const toggle = page.locator("#showReference");
    await toggle.click();
    await expect(names(page)).toHaveCount(2);
    await expect(page.locator(".quote-note").last()).toContainText("旧价");
    await toggle.click();
    s.overrides = [{ premium_rate: -25 }, { trade_date: "2026-06-10" }];
    await refresh(page);
    await expect(names(page)).toHaveCount(0);
    await toggle.click();
    await expect(board).toContainText("折溢价待核");
    await expect(board).toContainText("净值日晚于价格日");
    await expect(board).not.toContainText("-25.00%");
    s.overrides = [{ price_date: null, is_stale: true }, { price: 0 }];
    await refresh(page);
    await expect(board).toContainText("日期未知");
    await expect(board).toContainText("缺价格或净值");
    expect(
      await page.evaluate(
        () => document.documentElement.scrollWidth <= innerWidth + 1,
      ),
    ).toBe(true);
    expect(s.unexpected).toEqual([]);
  });
  test("服务响应或报价时点倒退，保留原始批次并警示", async ({ page }) => {
    const s = await fixture(page);
    s.meta = { source_time: "2026-06-12T14:55:00+08:00" };
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(2);
    for (const meta of [
      {
        source_time: "2026-06-12T14:50:00+08:00",
        generated_at: "2026-06-12T15:01:00+08:00",
      },
      { data_timestamp: "2026-06-12T14:59:00+08:00" },
      { latest_trading_date: "2026-06-11" },
    ]) {
      s.name = "不应替换";
      s.meta = meta;
      await refresh(page);
      await expect(page.getByRole("alert")).toContainText("倒退");
      await expect(names(page).first()).toContainText("松林");
    }
    expect(s.unexpected).toEqual([]);
  });
  test("拒收跨日缩水与来源缺失，允许休市和盘前回到有效收盘", async ({
    page,
  }) => {
    const s = await fixture(page);
    s.meta = { source_time: "2026-06-12T14:56:00+08:00" };
    await enter(page, "lof");
    await expect(names(page)).toHaveCount(2);
    s.name = "待核";
    s.meta = {
      data_type: "realtime",
      source_time: null,
      generated_at: "2026-06-12T15:01:00+08:00",
    };
    await refresh(page);
    await expect(page.getByRole("alert")).toContainText("缺少来源时点");
    await expect(names(page).first()).toContainText("松林");
    s.meta = {
      data_type: "closing",
      source_time: null,
      generated_at: "2026-06-12T15:03:00+08:00",
    };
    s.overrides = [{ trade_date: "2026-06-11", nav_date: "2026-06-11" }];
    await refresh(page);
    await expect(page.getByRole("alert")).toContainText("缺少来源时点");
    await expect(names(page).first()).toContainText("松林");
    s.overrides = [];
    s.shrink = true;
    s.meta = {
      latest_trading_date: "2026-06-15",
      source_time: "2026-06-15T09:40:00+08:00",
      generated_at: "2026-06-15T09:41:00+08:00",
    };
    await refresh(page);
    await expect(page.getByRole("alert")).toContainText("记录减少");
    await expect(names(page)).toHaveCount(2);
    s.shrink = false;
    for (const generated_at of [
      "2026-06-13T08:30:00+08:00",
      "2026-06-15T09:15:00+08:00",
    ]) {
      s.name = "有效收盘" + generated_at.slice(8, 10);
      s.meta = { data_type: "closing", generated_at, source_time: null };
      await refresh(page);
      await expect(page.getByRole("alert")).toHaveCount(0);
      await expect(names(page).first()).toContainText(s.name);
    }
    s.meta = {
      latest_trading_date: "2026-06-15",
      source_time: "2026-06-15T09:40:00+08:00",
      generated_at: "2026-06-15T09:41:00+08:00",
    };
    s.overrides = [{ price_date: "2026-06-15" }, { price_date: "2026-06-15" }];
    s.name = "次日开盘";
    await refresh(page);
    await expect(names(page).first()).toContainText("次日开盘");
    expect(s.unexpected).toEqual([]);
  });
  test("自选保留停牌和旧价，单板失效不清空其余条目", async ({ page }) => {
    const s = await fixture(page);
    await enter(page, "lof");
    await page.getByRole("button", { name: "加入自选 " + s.name }).click();
    await back(page);
    s.overrides = [
      {
        price_date: "2026-06-09",
        is_suspended: true,
        can_purchase: false,
        is_stale: true,
        premium_rate: null,
      },
    ];
    s.etfError = true;
    await enter(page, "favorites");
    await refresh(page);
    await expect(page.getByRole("alert")).toContainText("ETF");
    await expect(names(page)).toHaveCount(1);
    await expect(page.locator("#view-data")).toContainText("暂停申购");
    await expect(page.locator("#view-data")).toContainText("旧价");
    s.etfError = false;
    await refresh(page);
    await expect(page.getByRole("alert")).toHaveCount(0);
    await expect(names(page)).toHaveCount(1);
    expect(s.unexpected).toEqual([]);
  });
  test("成交额区间使用展示金额，路由切换取消输入法组合", async ({ page }) => {
    const s = await fixture(page);
    s.overrides = [{ amount: 100, filter_amount: 500 }, { amount: 300 }];
    await enter(page, "lof");
    await page.locator("#settingsBtn").click();
    await page.locator('[name="amount_min"]').fill("300");
    await page.locator('[name="amount_max"]').fill("400");
    await page.getByRole("button", { name: "应用", exact: true }).click();
    await expect(names(page)).toHaveCount(1);
    await expect(names(page)).toContainText("清泉");
    await page.dispatchEvent("#searchInput", "compositionstart");
    await page.evaluate(() => (location.hash = "/etf"));
    await expect(names(page).first()).toHaveText("合成山岳ETF");
    await page.fill("#searchInput", "000000");
    await expect(page.locator(".empty-state")).toContainText("没有符合");
    expect(s.unexpected).toEqual([]);
  });
  test("持仓 pct 保留零、缺失和低覆盖，详情内嵌快照回退", async ({ page }) => {
    const s = await fixture(page);
    s.holdings = [
      { code: "001", name: "甲", pct: 5.2 },
      { code: "002", name: "乙", pct: 0 },
      { code: "003", name: "丙" },
    ];
    s.holdingsError = true;
    s.overrides = [
      {
        holdings: s.holdings,
        holding_quarter: "2025Q4",
        latest_nav: 1.02,
        latest_nav_date: "2026-06-13",
      },
    ];
    await enter(page, "lof");
    await names(page).first().click();
    await expect(page.locator("dialog")).toContainText("1.0200");
    await page.locator(".holdingList summary").click();
    const weights = page.locator(".holdingList tbody tr td:first-of-type");
    await expect(page.locator(".holdingList")).toContainText("仅显示详情快照");
    await expect(weights).toHaveText(["5.20%", "0.00%", "—"]);
    s.holdingsError = false;
    await page.getByRole("button", { name: "重试持仓" }).click();
    await expect(page.locator(".holdingList")).toContainText("持仓覆盖较低");
    await expect(page.locator(".holdingList summary")).toContainText("2026Q1");
    await expect(weights).toHaveText(["5.20%", "0.00%", "—"]);
    expect(s.unexpected).toEqual([]);
  });
  test("回前台补拉且同步详情，断线后恢复", async ({ page }) => {
    await page.clock.install();
    const s = await fixture(page);
    await enter(page, "lof");
    await names(page).first().click();
    await expect.poll(() => s.details.length).toBe(1);
    await page.evaluate(() =>
      Object.defineProperty(document, "hidden", {
        value: true,
        configurable: true,
      }),
    );
    await page.clock.fastForward(301000);
    expect(s.lists).toHaveLength(1);
    s.overrides = [{ price: 1.2, premium_rate: 20 }];
    await page.evaluate(() => {
      Reflect.deleteProperty(document, "hidden");
      document.dispatchEvent(new Event("visibilitychange"));
      window.dispatchEvent(new Event("pageshow"));
    });
    await expect(page.locator("dialog[open]")).toContainText("+20.00%");
    await expect.poll(() => s.details.length).toBe(2);
    expect(s.lists).toHaveLength(2);
    await page.keyboard.press("Escape");
    await page.evaluate(() => {
      Object.defineProperty(navigator, "onLine", {
        value: false,
        configurable: true,
      });
      window.dispatchEvent(new Event("offline"));
    });
    await expect(page.getByRole("alert")).toContainText("离线");
    await page.evaluate(() => {
      Reflect.deleteProperty(navigator, "onLine");
      window.dispatchEvent(new Event("online"));
    });
    await expect.poll(() => s.lists.length).toBe(3);
    await expect(page.getByRole("alert")).toHaveCount(0);
    expect(s.unexpected).toEqual([]);
  });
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
