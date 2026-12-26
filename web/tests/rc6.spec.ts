import { test, expect, type Page } from "@playwright/test";
import AxeBuilder from "@axe-core/playwright";
import { computeProfit, halfEven } from "../src/profit";
import { onRequest } from "../functions/api/[[path]]";
const f = {
  name: "合成跨市场投资主题超长名称基金LOF",
  code: "990001",
  premium_rate: 2.35,
  profit_premium_rate: 2.3456,
  price: 1.023456,
  nav: 1,
  est_nav: 1.0234,
  est_premium_rate: 0.01,
  nav_date: "2026-01-02",
  trade_date: "2026-01-05",
  amount: 126789123456.12,
  turnover_rate: 34.64,
  volume: 230000000000,
  market: "SZ",
  fund_type: "指数型-股票",
  purchase_fee_rate: 0.15,
  redemption_fee_rate: 0.2,
  purchase_status: "open",
};
async function start(page: Page, mode = "identity") {
  let config: unknown = {
    visible: { change_pct: true },
    order: ["change_pct", "price"],
    extension: "keep",
  };
  const prefs = () => ({
    dark_mode: "light",
    page_size: 50,
    default_page: "lof",
    columns_config: config,
    show_suspended: false,
  });
  const user = {
    id: "u",
    email: "demo@example.invalid",
    nickname: "合成用户",
    role: "admin",
    has_avatar: false,
  };
  await page.route("**/api/v1/**", async (r) => {
    const req = r.request(),
      p = new URL(req.url()).pathname.slice(8);
    const send = (data: unknown) => r.fulfill({ json: { code: 0, data } });
    if (p === "auth/capabilities")
      return send({
        mode,
        registration: false,
        recovery: false,
        avatars: false,
        management: false,
        rules: false,
      });
    if (p === "funds")
      return r.fulfill({ json: { code: 0, data: [f], meta: { total: 1 } } });
    if (p === "funds/" + f.code) return send(f);
    if (p === "auth/login")
      return send({
        user,
        token: crypto.randomUUID(),
        expires_at: new Date(Date.now() + 600000).toISOString(),
      });
    if (p === "auth/me") return send(user);
    if (p === "settings") {
      if (req.method() === "PUT") config = req.postDataJSON().columns_config;
      return send(prefs());
    }
    if (p === "auth/logout") return send({ logged_out: true });
    if (p === "watchlist") return send([]);
    return r.fulfill({ status: 404 });
  });
  await page.addInitScript(() => {
    sessionStorage.setItem("jkc_next_agreed", "yes");
    localStorage.setItem(
      "lof_column_prefs_v1",
      JSON.stringify({ order: ["amount", "price", "nav"] }),
    );
    localStorage.setItem(
      "lof_column_presets_v1",
      JSON.stringify([{ name: "旧版存档", order: ["price", "amount"] }]),
    );
  });
  await page.goto("/");
  await expect(page.getByText(f.name)).toBeVisible();
  return () => config;
}
test("列设置沿用旧顺序、键盘与拖放、存档、确认及估算分组", async ({
  page,
}, info) => {
  await start(page);
  await page.getByText("指标设置").click();
  const selected = page.locator(".chosenRow");
  await expect(selected.first()).toHaveAttribute("data-col", "amount");
  await expect(page.getByLabel("我的预设")).toContainText("旧版存档");
  await page.getByText("净值对照", { exact: true }).click();
  const nav = page.getByRole("checkbox", { name: "确认净值", exact: true });
  await nav.press("Alt+ArrowUp");
  await expect(nav).toBeFocused();
  await expect(selected.first()).toHaveAttribute("data-col", "nav");
  if (info.project.name === "desktop") {
    await selected.first().dragTo(selected.nth(1));
    await expect(selected.first()).toHaveAttribute("data-col", "close");
  }
  await page.getByLabel("预设名称").fill("我的对照");
  await page.getByText("另存预设").click();
  await expect(page.getByLabel("我的预设")).toContainText("我的对照");
  expect(
    (
      await new AxeBuilder({ page })
        .withTags(["wcag2a", "wcag2aa", "wcag21aa"])
        .analyze()
    ).violations.map((x) => x.id),
  ).toEqual([]);
  await page.getByText("应用指标").click();
  await page.reload();
  await page.getByText("指标设置").click();
  await expect(page.getByLabel("我的预设")).toContainText("我的对照");
  await page.getByLabel("我的预设").selectOption({ label: "我的对照" });
  await page.getByText("删除", { exact: true }).click();
  await page.getByText("取消", { exact: true }).click();
  await expect(page.getByLabel("我的预设")).toContainText("我的对照");
  await page.keyboard.press("Escape");
  if (info.project.name === "phone") {
    await page.getByText("更多指标").click();
    for (const width of [320, 390, 430]) {
      await page.setViewportSize({ width, height: 844 });
      expect(
        await page.evaluate(
          () =>
            Array.from(
              document.querySelectorAll(
                ".fund, .fund dl, .metrics, .fund .line",
              ),
            ).every((el) => el.scrollWidth <= el.clientWidth + 1) &&
            document.documentElement.scrollWidth <= innerWidth,
        ),
      ).toBe(true);
    }
    await page.getByText("切换表格").click();
  }
  for (const label of ["确认净值", "估算净值", "估算折溢价"])
    await expect(
      page.getByRole("columnheader", { name: label, exact: true }),
    ).toHaveCount(1);
});
for (const mode of ["identity", "accounts", "off"])
  test("账号能力声明 " + mode, async ({ page }) => {
    const saved = await start(page, mode);
    await page.getByText("用户中心").click();
    await expect(
      page.getByRole("button", { name: "注册", exact: true }),
    ).toHaveCount(0);
    await expect(
      page.getByRole("button", { name: "找回密码", exact: true }),
    ).toHaveCount(0);
    if (mode === "off") {
      await expect(page.getByText(/登录暂未开放/)).toBeVisible();
      await expect(page.getByLabel("密码", { exact: true })).toHaveCount(0);
      return;
    }
    await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
    await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
    await page.getByRole("button", { name: "登录", exact: true }).click();
    await page.getByText("我的账户").click();
    await expect(page.getByText(/当前站点未开放账号管理/)).toBeVisible();
    await expect(page.locator('input[type="file"]')).toHaveCount(0);
    await expect(page.getByLabel("昵称", { exact: true })).toHaveCount(
      mode === "accounts" ? 1 : 0,
    );
    await page.keyboard.press("Escape");
    await page.getByText("指标设置").click();
    await expect(page.getByText("保存指标")).toBeEnabled();
    await expect(page.getByLabel("我的预设")).toHaveCount(0);
    await page.getByText("成交分析").click();
    await page.getByText("保存指标").click();
    await expect.poll(saved).toMatchObject({
      extension: "keep",
      jkc_web_v1: expect.arrayContaining(["change_amount"]),
    });
    await page.getByText("我的账户").click();
    await page.getByText("退出登录").click();
    await page.getByText("指标设置").click();
    await expect(page.getByLabel("我的预设")).toContainText("旧版存档");
  });
test("Pages 受限默认不因额外功能标志开放注册", async () => {
  for (const mode of ["accounts", "identity", "off"]) {
    const r = await onRequest({
      env: {
        JKC_API_ORIGIN: "https://api.jinkuaicha.com",
        JKC_ACCOUNT_MODE: mode,
        JKC_ACCOUNT_FEATURES: "registration,avatars",
      },
      request: new Request("https://preview.invalid/api/v1/auth/capabilities"),
    });
    const d = (await r.json()).data;
    expect(d.mode).toBe(mode);
    expect(d.registration).toBe(mode === "accounts");
    expect(d.avatars).toBe(mode === "accounts");
    expect(d.recovery).toBe(false);
    expect(r.headers.get("cache-control")).toContain("no-store");
  }
});
test("四位费率与分对账，限额只用于申购，成本不足不报零收益", async () => {
  const c = { capital: "1000", commission: "1.5", minimum: "5" };
  expect(computeProfit({ premium: 2.3456, fee: 0.15 }, c)).toEqual({
    available: true,
    capital: 1000,
    amount: 16.96,
    rate: 1.6956,
  });
  expect(computeProfit({ premium: 2.3456, fee: 0.15, limit: 500 }, c)).toEqual({
    available: true,
    capital: 500,
    amount: 5.98,
    rate: 1.1956,
  });
  expect(computeProfit({ premium: -2.3456, fee: 0.2, limit: 0 }, c)).toEqual({
    available: true,
    capital: 1000,
    amount: 16.46,
    rate: 1.6456,
  });
  for (const b of [
    { premium: 0, fee: 0 },
    { premium: 1, fee: null },
    { premium: 1, fee: 0, limit: 0 },
    { premium: -1, fee: 0, blocked: true },
    { premium: 2, fee: 0, halted: true },
    { premium: 0.5, fee: 0 },
  ]) {
    expect(computeProfit(b, c).available).toBe(false);
  }
  for (const [p, amount] of [
    [1.005, 1],
    [1.015, 1.02],
  ] as const)
    expect(
      computeProfit(
        { premium: p, fee: 0 },
        { capital: "100", commission: "0", minimum: "0" },
      ),
    ).toMatchObject({ amount });
  expect(halfEven(-5n, 2n)).toBe(-2n);
  expect(
    computeProfit({ premium: 2, fee: 0 }, { ...c, capital: "1.001" }).available,
  ).toBe(false);
});

test("相邻版本资源切换失败不替换首页，旧标签与最近两代可离线使用", async ({
  browser,
}) => {
  const { createServer } = await import("node:http");
  const { readFileSync } = await import("node:fs");
  const file = readFileSync("dist/sw.js");
  let release = "aaa111",
    broken = "";
  let failures = 0;
  const server = createServer((req, res) => {
    const path = new URL(req.url!, "http://localhost").pathname;
    if (path === "/sw.js") {
      res
        .writeHead(200, {
          "content-type": "application/javascript",
          "cache-control": "no-cache",
        })
        .end(file);
      return;
    }
    if (path === "/") {
      res
        .writeHead(200, { "content-type": "text/html" })
        .end(
          '<!DOCTYPE html><html><head><link rel="stylesheet" href="/assets/index-' +
            release +
            '.css"><script type="module" src="/assets/index-' +
            release +
            '.js"></script></head><body><p>loading</p></body></html>',
        );
      return;
    }
    if (path.startsWith("/assets/") && path.includes(release)) {
      if (broken && path.endsWith(broken)) {
        failures++;
        res
          .writeHead(broken === "css" ? 200 : 503, {
            "content-type": "text/html",
          })
          .end("<html>broken</html>");
        return;
      }
      if (path.endsWith(".js"))
        res
          .writeHead(200, { "content-type": "application/javascript" })
          .end(
            'document.querySelector("p").textContent="' +
              release +
              '";navigator.serviceWorker.register("/sw.js",{scope:"/",updateViaCache:"none"});',
          );
      else
        res
          .writeHead(200, { "content-type": "text/css" })
          .end("p{--version:" + release + "}");
      return;
    }
    res.writeHead(404).end();
  });
  await new Promise<void>((done) => server.listen(0, "127.0.0.1", done));
  const ctx = await browser.newContext({ serviceWorkers: "allow" });
  try {
    const a = server.address();
    if (!a || typeof a === "string") throw Error();
    const root = "http://127.0.0.1:" + a.port + "/";
    const first = await ctx.newPage(),
      next = await ctx.newPage();
    const check = async (page: Page, expected: string) => {
      await expect(page.locator("p")).toHaveText(expected);
      expect(
        await page
          .locator("p")
          .evaluate((el) =>
            getComputedStyle(el).getPropertyValue("--version").trim(),
          ),
      ).toBe(expected);
    };
    await first.goto(root);
    await first.waitForFunction(() => !!navigator.serviceWorker.controller);
    await first.evaluate(() => caches.open("keep-my-cache").then(() => true));
    await check(first, "aaa111");
    for (const fail of ["js", "css"]) {
      // A hashed asset is immutable. Give each broken build a fresh URL
      // so a good stylesheet from the first attempt cannot hide the second fault.
      release = fail === "js" ? "bad111" : "bad222";
      broken = fail;
      const before = failures;
      await next.goto(root);
      await check(next, "aaa111");
      expect(failures).toBeGreaterThan(before);
      await ctx.setOffline(true);
      await next.reload();
      await check(next, "aaa111");
      await ctx.setOffline(false);
    }
    broken = "";
    release = "bbb222";
    await next.reload();
    await check(next, "bbb222");
    await ctx.setOffline(true);
    await next.reload();
    await check(next, "bbb222");
    await check(first, "aaa111");
    expect(
      await first.evaluate(
        async () => (await fetch("/assets/index-aaa111.js")).ok,
      ),
    ).toBe(true);
    await ctx.setOffline(false);
    release = "ccc333";
    await next.reload();
    await check(next, "ccc333");
    const kept = await next.evaluate(async () => ({
      names: await caches.keys(),
      paths: (await (await caches.open("jkc-web-static-v2")).keys()).map(
        (r) => new URL(r.url).pathname,
      ),
    }));
    expect(kept.names).toContain("keep-my-cache");
    expect(kept.paths.filter((p) => p.includes("aaa111"))).toHaveLength(0);
    for (const id of ["bbb222", "ccc333"])
      expect(kept.paths.filter((p) => p.includes(id))).toHaveLength(2);
    await ctx.setOffline(true);
    await first.reload();
    await check(first, "ccc333");
  } finally {
    await ctx.close();
    server.closeAllConnections();
    await new Promise<void>((done) => server.close(() => done()));
  }
});

test("确认测算与本机成本在四位依据上对账，自定义输入不发往接口", async ({
  page,
}) => {
  await start(page);
  const { profit_premium_rate: premium, ...legacy } = f;
  await page.route("**/funds/990001", (r) =>
    r.fulfill({ json: { code: 0, data: legacy } }),
  );
  let calls = 0;
  await page.route("**/funds/990001/profit**", (r) => {
    const url = new URL(r.request().url());
    calls++;
    expect(url.search).toBe(
      calls === 1 ? "?commission_min=0&commission_rate=0" : "",
    );
    return r.fulfill({
      json: {
        code: 0,
        data: {
          code: f.code,
          capital: 1000,
          amount: calls === 1 ? 21.96 : 16.96,
          rate: calls === 1 ? 2.1956 : 1.6956,
          available: true,
          breakdown: {
            premium_rate: premium,
            purchase_fee_rate: 0.15,
            purchase_limit: null,
          },
        },
      },
    });
  });
  await page.getByText(f.name).click();
  await page.getByText(/套利测算/).click();
  const capital = page.getByLabel("本金（元）");
  await capital.fill("500");
  await page.getByText("获取确认测算依据").click();
  const result = page.locator(".profit [role=status]");
  await expect(result).toContainText("预计差额 5.98元 · 1.1956%");
  await capital.fill("1000");
  await page.getByText("按确认净值测算").click();
  await expect(result).toContainText("预计差额 16.96元 · 1.6956%");
  await capital.fill("777.77");
  await expect(result).toContainText("预计差额 12.08元");
  expect(calls).toBe(2);
});

test("确认四位明确空值不能回填，正负方向不串用，拒绝跨日和价差漂移", async ({
  page,
}) => {
  await start(page);
  let basis: number | null = null,
    calls = 0,
    day = f.trade_date,
    spread = f.profit_premium_rate,
    dates = 0;
  await page.route("**/funds/990001", (r) =>
    r.fulfill({
      json: {
        code: 0,
        data: {
          ...f,
          trade_date: dates ? "2026-01-06" : f.trade_date,
          profit_premium_rate: basis,
        },
      },
    }),
  );
  await page.route("**/funds/990001/profit**", (r) => {
    calls++;
    expect(new URL(r.request().url()).search).toBe("");
    return r.fulfill({
      json: {
        code: 0,
        data: {
          code: f.code,
          trade_date: day || undefined,
          capital: 1000,
          amount: 16.96,
          rate: 1.6956,
          available: true,
          breakdown: {
            premium_rate: spread,
            purchase_fee_rate: 0.15,
            purchase_limit: null,
          },
        },
      },
    });
  });
  async function open() {
    await page.getByText(f.name).click();
    await page.getByText(/套利测算/).click();
  }
  const profit = page.locator(".profit"),
    capital = page.getByLabel("本金（元）");
  await open();
  await expect(profit).toContainText("缺少有效确认折溢价");
  await capital.fill("700");
  await expect(profit.locator("button")).toHaveCount(0);
  await expect(profit).not.toContainText("预计差额");
  await page.keyboard.press("Escape");
  basis = -2.3456;
  await open();
  await capital.fill("700");
  await expect(profit).toContainText("测算折溢价 -2.3456%");
  await expect(profit).toContainText("赎回费率 0.2000%");
  await expect(profit).toContainText("预计差额 10.02元");
  expect(calls).toBe(0);
  await page.keyboard.press("Escape");
  basis = f.profit_premium_rate;
  for (const kind of ["same", "day", "spread", "refresh"]) {
    day =
      kind === "refresh" ? "" : kind === "day" ? "2026-01-06" : f.trade_date;
    spread = kind === "spread" ? 2.3455 : basis;
    await open();
    if (kind === "refresh") dates++;
    await page.getByText("按确认净值测算").click();
    if (kind === "same") await expect(profit).toContainText("预计差额 16.96元");
    else {
      await expect(profit.getByRole("alert")).toContainText("重新获取详情");
      await capital.fill("700");
      await expect(profit).not.toContainText("预计差额");
    }
    await page.keyboard.press("Escape");
  }
  expect(calls).toBe(4);
});
