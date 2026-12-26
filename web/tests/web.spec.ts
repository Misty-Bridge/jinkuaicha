import { test, expect, type Page } from "@playwright/test";
import AxeBuilder from "@axe-core/playwright";
const fund = {
  name: "合成测试基金",
  code: "000001",
  market: "SH",
  trade_date: "2026-01-05",
  nav_date: "2026-01-02",
  price: 1.1,
  nav: 1,
  premium_rate: 10,
  change_pct: -0.23,
  amount: 1000000,
  turnover_rate: 0.3,
  est_nav: 1.09,
  est_nav_time: "2026-01-05T06:15:00Z",
  est_premium_rate: 0.92,
};
async function setup(page: Page, role = "user") {
  let fault = "",
    query = new URLSearchParams(),
    current = 0;
  const cloud: string[][] = [[], [], []];
  await page.route("**/api/v1/**", async (route) => {
    const req = route.request(),
      url = new URL(req.url()),
      path = url.pathname.slice(8);
    const send = (data: unknown, meta?: unknown) =>
      route.fulfill({ json: { code: 0, data, meta } });
    if (path === "funds" || path === "funds/query") {
      query = url.searchParams;
      if (path === "funds/query") {
        expect(url.search).toBe("");
        expect(req.method()).toBe("POST");
        query = new URLSearchParams(req.postDataJSON());
      }
      if (fault === "html")
        return route.fulfill({
          status: 200,
          contentType: "text/html",
          body: "<html></html>",
        });
      if (fault === "503") return route.fulfill({ status: 503 });
      const empty = query.get("search") === "空";
      return send(
        empty
          ? []
          : path === "funds/query"
            ? [fund]
            : [
                fund,
                {
                  ...fund,
                  code: "000002",
                  name: "合成跨境基金",
                  premium_rate: null,
                  est_premium_rate: null,
                  fund_type: "QDII",
                },
              ],
        {
          total: empty ? 0 : 125,
          latest_trading_date: fund.trade_date,
          data_timestamp: "2026-01-05T06:15:00Z",
          kpi: {
            premium_count: 50,
            discount_count: 45,
            flat_count: 10,
            avg_premium_rate: 1.2,
          },
        },
      );
    }
    if (path.endsWith("/chart"))
      return send([
        { date: "2026-01-05", price: 1.1 },
        { date: "2026-01-06", price: 1.2 },
      ]);
    if (path.startsWith("funds/")) return send(fund);
    if (path === "auth/capabilities")
      return send({
        mode: "accounts",
        registration: true,
        recovery: true,
        avatars: true,
        management: true,
        rules: true,
      });
    if (path === "auth/login") {
      current++;
      return send({
        user: { role, id: String(current), email: "demo@example.invalid" },
        token: crypto.randomUUID(),
        expires_at: new Date(Date.now() + 60000).toISOString(),
      });
    }
    if (path === "auth/logout") return send({ logged_out: true });
    if (path === "auth/register")
      return send({ accepted: true, verification_required: true });
    if (path === "auth/verify") return send({ verified: true });
    if (path === "auth/recover") return send({ accepted: true });
    if (path === "auth/reset") return send({ reset: true });
    if (path === "settings")
      return send({
        dark_mode: "light",
        page_size: 50,
        show_suspended: true,
        default_page: "lof",
        columns_config: null,
      });
    if (path.startsWith("watchlist")) {
      if (fault === "expired") return route.fulfill({ status: 401 });
      const data = cloud[current]!;
      if (req.method() === "POST") {
        data.push(req.postDataJSON().fund_code);
        return send({ added: true, fund_code: fund.code });
      }
      if (req.method() === "DELETE") {
        data.pop();
        return send({ deleted: true });
      }
      return send(data.map((fund_code) => ({ fund_code })));
    }
    return route.fulfill({ status: 503 });
  });
  await page.goto("/?api=https://invalid.example/");
  await page.getByText("同意并进入").click();
  await expect(page.getByText(fund.name)).toBeVisible();
  return {
    query: () => query,
    fault: (v: string) => {
      fault = v;
    },
    cloud,
  };
}
async function axe(page: Page) {
  const result = await new AxeBuilder({ page })
    .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa"])
    .analyze();
  expect(
    result.violations.map((v) => [v.id, v.nodes.map((n) => n.target)]),
  ).toEqual([]);
}
test("全局查询、口径与键盘详情", async ({ page }, info) => {
  const t = await setup(page);
  expect(t.query().get("size")).toBe("50");
  expect(
    await page.evaluate(
      () => document.documentElement.scrollWidth <= innerWidth,
    ),
  ).toBe(true);
  await page.screenshot({ path: info.outputPath("synthetic.png") });
  await axe(page);
  await page.getByText("折价优先").click();
  await expect.poll(() => t.query().get("order")).toBe("asc");
  await page.getByLabel("下一页").click();
  await expect.poll(() => t.query().get("page")).toBe("2");
  await page.getByText("ETF 基金", { exact: true }).click();
  await expect.poll(() => t.query().get("filter_mode")).toBe("etf");
  await page.getByText("筛选", { exact: true }).click();
  await page.getByLabel("最低成交额").fill("300");
  await page.getByRole("button", { name: "应用" }).click();
  await expect.poll(() => t.query().get("amount_min")).toBe("300");
  await page.getByLabel("净值口径").selectOption("est");
  await expect(page.getByText("+0.92%")).toBeAttached();
  await page.getByText(fund.name).press("Enter");
  await expect(page.getByRole("dialog").getByText(/14:15/)).toBeVisible();
  await axe(page);
  await page.keyboard.press("Escape");
  await expect(page.getByRole("dialog")).toHaveCount(0);
  await page.getByLabel("搜索基金").fill("空");
  await expect(
    page.getByText("没有符合条件的基金", { exact: false }),
  ).toBeVisible();
});
test("异常与断网", async ({ page, context }) => {
  const t = await setup(page);
  t.fault("503");
  await page.getByRole("button", { name: "刷新" }).click();
  await expect(page.getByRole("alert")).toContainText("可能已过期");
  await context.setOffline(true);
  await expect(page.getByRole("alert")).toContainText("离线");
  t.fault("html");
  await context.setOffline(false);
  await expect(page.getByRole("alert")).toContainText("格式异常");
  t.fault("");
  await page.getByText("重试", { exact: true }).click();
  await expect(page.getByRole("alert")).toHaveCount(0);
});
test("自选迁入与账号隔离", async ({ page }) => {
  const t = await setup(page);
  await page.getByLabel("加入自选 " + fund.name).click();
  await page.getByRole("link", { name: "我的自选" }).click();
  await expect.poll(() => t.query().get("codes")).toBe(fund.code);
  for (let i = 1; i <= 2; i++) {
    await page.getByText("用户中心", { exact: true }).click();
    await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
    await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
    if (i === 1) {
      const move = page.getByRole("checkbox");
      await expect(move).not.toBeChecked();
      await move.check();
    }
    await page.getByRole("button", { name: "登录", exact: true }).click();
    await expect(page.getByText("我的账户")).toBeVisible();
    if (i === 1) {
      await expect.poll(() => t.cloud[1]?.length).toBe(1);
      await expect(page.getByLabel("取消自选 " + fund.name)).toBeEnabled();
      await page.getByText("我的账户").click();
      await page.getByText("退出登录").click();
    } else {
      await expect(page.getByText(/点亮基金/)).toBeVisible();
      expect(t.cloud[2]).toEqual([]);
    }
  }
});
test("注册验证、找回与重置", async ({ page }) => {
  await setup(page);
  await page.getByText("用户中心").click();
  await page.getByRole("button", { name: "注册", exact: true }).click();
  await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
  await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
  await page.getByRole("checkbox").check();
  await page.getByRole("button", { name: "注册", exact: true }).click();
  await expect(page.getByRole("dialog").getByRole("status")).toContainText(
    "已登记",
  );
  await page.getByLabel("邮箱验证码").fill(crypto.randomUUID());
  await page.getByLabel("新密码").fill(crypto.randomUUID());
  await page.getByRole("button", { name: "验证邮箱" }).click();
  await expect(page.getByRole("dialog").getByRole("status")).toContainText(
    "验证通过",
  );
  await page.getByRole("button", { name: "找回密码" }).click();
  await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
  await page.getByRole("button", { name: "找回密码" }).click();
  await page.getByLabel("重置码").fill(crypto.randomUUID());
  await page.getByLabel("新密码").fill(crypto.randomUUID());
  await page.getByRole("button", { name: "重置密码" }).click();
  await expect(page.getByRole("dialog").getByRole("status")).toContainText(
    "密码已更新",
  );
});

test("旧本机仅游客可见，拒绝默认合并，过期回退游客", async ({ page }) => {
  await page.addInitScript(() => {
    localStorage.setItem("lof_favorites", JSON.stringify(["000002"]));
    localStorage.setItem("sb_remember_pwd", "");
  });
  const t = await setup(page);
  expect(
    await page.evaluate(() =>
      Object.keys(localStorage).includes("sb_remember_pwd"),
    ),
  ).toBe(false);
  await page.getByText("用户中心").click();
  await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
  await page
    .getByLabel("密码", { exact: true })
    .fill(crypto.randomUUID().slice(0, 8));
  await expect(page.getByRole("checkbox")).not.toBeChecked();
  await page.getByRole("button", { name: "登录", exact: true }).click();
  await expect(page.getByLabel("加入自选 合成跨境基金")).toBeEnabled();
  expect(t.cloud[1]).toEqual([]);
  t.fault("expired");
  await page.getByLabel("加入自选 合成跨境基金").click();
  await expect(page.getByRole("alert")).toContainText("登录已失效");
  await expect(page.getByLabel("取消自选 合成跨境基金")).toBeEnabled();
});
test("弱网旧响应不覆盖新板块，静态协议可读", async ({ page }) => {
  await setup(page);
  await page.route("**/funds?**search=old", async (r) => {
    await new Promise((resolve) => setTimeout(resolve, 900));
    await r
      .fulfill({ json: { code: 0, data: [], meta: { total: 0 } } })
      .catch(() => {});
  });
  const pending = page.waitForRequest((r) => r.url().endsWith("search=old"));
  await page.getByLabel("搜索基金").fill("old");
  await pending;
  await page.getByRole("link", { name: "ETF 基金" }).click();
  await expect(page.locator("h1")).toContainText("ETF");
  await page.waitForTimeout(1100);
  await expect(page.getByText(fund.name)).toBeVisible();
  await page.getByLabel("切换深色模式").click();
  await axe(page);
  for (const name of ["privacy", "agreement"]) {
    await page.goto("/pages/" + name + ".html");
    await expect(page.getByRole("link", { name: /返回首页/ })).toBeVisible();
    await expect(page.locator("body")).toContainText("请勿在帖内提交个人信息");
    await expect(page.locator("body")).toContainText(
      "涉及账号的事项须另行核实身份",
    );
    if (process.env.JKC_PUBLIC_FEEDBACK_URL === undefined)
      await expect(
        page.getByRole("link", { name: "打开公开反馈渠道" }),
      ).toHaveAttribute(
        "href",
        "https://github.com/Misty-Bridge/jinkuaicha/issues",
      );
    await expect(page.locator("body")).toContainText(
      /公开反馈渠道尚未开放|打开公开反馈渠道/,
    );
    await axe(page);
  }
});

test("窄屏卡片、指标设置、空态和服务异常", async ({ page }) => {
  const t = await setup(page);
  async function fits() {
    const overflow = await page.evaluate(() =>
      [
        document.documentElement,
        ...document.querySelectorAll("dialog[open],.fund,.tools,.view,section"),
      ].flatMap((el) => {
        const max =
          el === document.documentElement ? innerWidth : el.clientWidth + 1;
        return el.scrollWidth > max
          ? [
              {
                viewport: innerWidth,
                element: el.tagName,
                classes: el.className,
                actual: el.scrollWidth,
                max,
              },
            ]
          : [];
      }),
    );
    expect(overflow).toEqual([]);
  }
  for (const width of [320, 390, 430]) {
    await page.setViewportSize({ width, height: 844 });
    if (await page.getByText("切换卡片").count())
      await page.getByText("切换卡片").click();
    await expect(page.locator(".fund").first()).toContainText("1.0000");
    await expect(page.locator(".fund .metrics").first()).toHaveCSS(
      "display",
      "grid",
    );
    expect(
      await page
        .locator(".fund .metrics")
        .first()
        .evaluate(
          (el) =>
            new Set(
              [...el.children].map(
                (child) => child.getBoundingClientRect().top,
              ),
            ).size,
        ),
    ).toBe(1);
    await fits();
    await page.getByText("更多指标").first().click();
    await fits();
    await page.getByText("收起指标").first().click();
    await page.getByText("指标设置").click();
    await page.getByLabel("三日均溢价", { exact: true }).check();
    await page.getByText("应用指标").click();
    await page.getByText("切换表格").click();
    await expect(
      page.getByRole("columnheader", { name: "三日均溢价" }),
    ).toBeAttached();
    await page.getByText("切换卡片").click();
    await page.getByLabel("切换深色模式").click();
    await page.getByText(fund.name).click();
    await fits();
    await page.keyboard.press("Escape");
    await expect(page.locator("dialog[open]")).toHaveCount(0);
    await page.getByText("用户中心").click();
    await fits();
    await page.keyboard.press("Escape");
    await page.getByText("筛选", { exact: true }).click();
    await fits();
    await page.getByText("筛选", { exact: true }).click();
    await page.getByLabel("搜索基金").fill("空");
    await expect(page.getByText(/没有符合/)).toBeVisible();
    await fits();
    await page.getByText("清除筛选").click();
    await expect(page.getByText(fund.name)).toBeVisible();
    t.fault("html");
    await page.getByRole("button", { name: "刷新" }).click();
    await expect(page.getByRole("alert")).toContainText("格式异常");
    await fits();
    t.fault("");
    await page.getByText("重试", { exact: true }).click();
    await expect(page.getByRole("alert")).toHaveCount(0);
    await page.getByLabel("切换浅色模式").click();
  }
});
test("首次进入不偏移，服务未开通时不显示成功", async ({ page }) => {
  await setup(page);
  expect(await page.evaluate(() => scrollY)).toBe(0);
  await page.getByText("用户中心").click();
  await expect(page.getByRole("button", { name: "验证邮箱" })).toHaveCount(0);
  await expect(page.getByRole("button", { name: "重置密码" })).toHaveCount(0);
  await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
  await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
  await page.getByRole("button", { name: "登录", exact: true }).click();
  await page.getByText("我的账户").click();
  for (const name of ["行情提醒", "公式管理", "公式分组"]) {
    await page.getByRole("button", { name }).click();
    await expect(page.getByText(name + "暂不可用")).toBeVisible();
  }
});
test("PWA 只缓存静态资源，离线刷新可打开页面", async ({ browser, baseURL }) => {
  const context = await browser.newContext({
    baseURL,
    serviceWorkers: "allow",
  });
  try {
    const page = await context.newPage();
    await context.route("**/api/v1/**", (r) =>
      r.fulfill({ json: { code: 0, data: [], meta: { total: 0 } } }),
    );
    await page.goto("/");
    await page.getByText("同意并进入").click();
    await page.evaluate(async () => {
      await navigator.serviceWorker.ready;
    });
    await page.reload();
    await expect(
      page.getByRole("heading", { name: /折溢价监控/ }),
    ).toBeVisible();
    await expect
      .poll(() =>
        page.evaluate(async () => {
          const cache = await caches.open("jkc-web-static-v2");
          return (await cache.keys()).map((r) => new URL(r.url).pathname);
        }),
      )
      .toEqual(
        expect.arrayContaining([
          "/",
          expect.stringMatching(/\.js$/),
          expect.stringMatching(/\.css$/),
        ]),
      );
    expect(
      await page.evaluate(async () => {
        const cache = await caches.open("jkc-web-static-v2");
        return (await cache.keys()).some((r) => r.url.includes("/api/"));
      }),
    ).toBe(false);
    await context.unroute("**/api/v1/**");
    await context.setOffline(true);
    await page.reload();
    await expect(page.getByRole("alert")).toContainText("离线");
  } finally {
    await context.close();
  }
});

for (const role of ["user", "admin"]) {
  test("账号权限、二次确认与撤销 " + role, async ({ page }) => {
    await setup(page, role);
    const id = crypto.randomUUID();
    let applied = false;
    await page.route("**/admin/users**", (r) => {
      if (r.request().method() === "GET")
        return r.fulfill({
          json: {
            code: 0,
            data: [
              {
                id,
                role: "user",
                nickname: "合成目标",
                state: applied ? "banned" : "active",
              },
            ],
          },
        });
      applied = true;
      return r.fulfill({ json: { code: 0, data: { id, revoked: true } } });
    });
    await page.route("**/auth/close", (r) => {
      applied = true;
      return r.fulfill({
        json: { code: 0, data: { closed: true, cleanup_pending: true } },
      });
    });
    await page.getByText("用户中心").click();
    await page.getByLabel("邮箱", { exact: true }).fill("demo@example.invalid");
    await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
    await page.getByRole("button", { name: "登录", exact: true }).click();
    await page.getByText("我的账户").click();
    if (role === "admin") {
      await page.getByText("账号管理", { exact: true }).click();
      await page.getByRole("button", { name: "封禁", exact: true }).click();
      await page.getByLabel("管理员当前密码").fill(crypto.randomUUID());
      expect(applied).toBe(false);
      await page.getByRole("button", { name: "确认操作" }).click();
      await expect(page.getByText(/合成目标 · 用户 · 已封禁/)).toBeVisible();
    } else {
      await expect(page.getByText("账号管理", { exact: true })).toHaveCount(0);
      await page.getByText("注销账号", { exact: true }).click();
      await page.getByLabel("当前密码").fill(crypto.randomUUID());
      await page.getByRole("button", { name: "确认注销" }).click();
      expect(applied).toBe(false);
      await page.getByLabel(/永久注销/).check();
      await page.getByRole("button", { name: "确认注销" }).click();
      await expect(page.getByRole("alert")).toContainText("账号已注销");
    }
    expect(applied).toBe(true);
  });
}
test("前端构建只有同源接口，金额、空值与四舍五入", async ({
  page,
  baseURL,
}) => {
  const { decimal, money, pct, tone } = await import("../src/api");
  expect([
    money(9999.99),
    money(10000),
    money(-10000),
    money(100000000),
    money(99999999.99),
    money(null),
  ]).toEqual([
    "9999.99元",
    "1.00万元",
    "-1.00万元",
    "1.00亿元",
    "1.00亿元",
    "—",
  ]);
  expect([
    pct(-0),
    pct(-0.001),
    pct(0.001),
    tone(-0.001),
    decimal(-0.00004, 4),
    decimal(undefined, 3),
    decimal(NaN),
  ]).toEqual(["0.00%", "0.00%", "0.00%", "", "0.0000", "—", "—"]);
  const origins = new Set<string>();
  page.on("request", (r) => origins.add(new URL(r.url()).origin));
  await setup(page);
  await page.route("**/chart?**", (r) =>
    r.fulfill({
      json: {
        code: 0,
        data: [
          { date: "2026-01-05", price: 1.3397871649324677, nav: null },
          { date: "2026-01-06", price: 1.329, nav: 1 },
        ],
      },
    }),
  );
  await page.getByText(fund.name).click();
  await expect(
    page.getByRole("img", { name: "价格范围 1.329 至 1.340 元" }),
  ).toBeVisible();
  await expect(page.locator("figcaption")).toContainText("1.329 ~ 1.340 元");
  await page.getByText("查看每日价格与净值").click();
  await expect(page.getByRole("dialog")).not.toContainText("1.339787");
  expect([...origins]).toEqual([baseURL]);
});
test("首屏空搜索不会重置立即翻到的第二页", async ({ page }) => {
  await page.clock.install();
  await page.clock.pauseAt(new Date(Date.now() + 1000));
  const t = await setup(page);
  await page.getByLabel("下一页").click();
  await expect.poll(() => t.query().get("page")).toBe("2");
  await page.clock.fastForward(500);
  await expect(page.getByLabel("上一页")).toBeEnabled();
  expect(t.query().get("page")).toBe("2");
});

test("180 只自选按完整集合查询，不写请求地址或响应缓存", async ({ page }) => {
  const codes = Array.from({ length: 180 }, (_, i) =>
    String(i + 1).padStart(6, "0"),
  );
  await page.addInitScript(
    (c) => localStorage.setItem("lof_favorites", JSON.stringify(c)),
    codes,
  );
  await setup(page);
  let count = 0;
  await page.route("**/funds/query", (r) => {
    const req = r.request(),
      p = req.postDataJSON();
    expect(req.method()).toBe("POST");
    expect(new URL(req.url()).search).toBe("");
    expect(req.headers().authorization).toBeUndefined();
    expect(JSON.stringify(p.codes) === JSON.stringify(codes)).toBe(true);
    expect(typeof p.size).toBe("number");
    expect(typeof p.page).toBe("number");
    const matches = codes.filter((c) => c.includes(p.search ?? ""));
    if (p.order === "desc") matches.reverse();
    count++;
    return r.fulfill({
      json: {
        code: 0,
        meta: {
          total: matches.length,
          kpi: {
            premium_count: matches.length,
            discount_count: 0,
            flat_count: 0,
            avg_premium_rate: 1,
          },
        },
        data: matches
          .slice((p.page - 1) * p.size, p.page * p.size)
          .map((code) => ({ ...fund, code, name: "自选测试" + code })),
      },
    });
  });
  await page.getByRole("link", { name: "我的自选" }).click();
  await expect(page.locator(".summary b")).toHaveText("180");
  await expect(page.locator(".name").first()).toContainText("000180");
  await page.getByText("折价优先").click();
  await expect(page.locator(".name").first()).toContainText("000001");
  await page.getByText("末页").click();
  await expect(page.locator(".name")).toHaveCount(30);
  await expect(page.locator(".name").first()).toContainText("000151");
  await page.getByLabel("搜索基金").fill("000176");
  await expect(page.locator(".name")).toHaveCount(1);
  await expect(page.locator(".name").first()).toContainText("000176");
  expect(count).toBeGreaterThanOrEqual(4);
  expect(
    await page.evaluate(async () => {
      for (const name of await caches.keys())
        if (
          (await (await caches.open(name)).keys()).some((r) =>
            r.url.includes("/api/"),
          )
        )
          return true;
      return false;
    }),
  ).toBe(false);
});

test("三个可选筛选、未提供费率与自定义测算隐私", async ({ page }) => {
  const t = await setup(page);
  const keys = ["show_suspended", "show_unpurchasable", "show_missing_premium"];
  for (const key of keys) expect(t.query().has(key)).toBe(false);
  await page.getByText("筛选", { exact: true }).click();
  for (const key of keys) await page.locator('[name="' + key + '"]').check();
  await page.getByRole("button", { name: "应用" }).click();
  for (const key of keys)
    await expect.poll(() => t.query().get(key)).toBe("true");
  let calls = 0;
  await page.route("**/funds/000001/profit**", async (r) => {
    calls++;
    expect(new URL(r.request().url()).search).toBe("");
    await r.fulfill({
      json: {
        code: 0,
        data: {
          code: fund.code,
          available: false,
          rate: 0,
          amount: 0,
          capital: 0,
          reason: "缺少申购费率",
        },
      },
    });
  });
  await page.getByText(fund.name).click();
  await page.getByText(/套利测算/).click();
  await page.getByRole("button", { name: "按确认净值测算" }).click();
  await expect(page.getByText("缺少申购费率", { exact: true })).toBeVisible();
  await expect(page.getByText(/预计差额/)).toHaveCount(0);
  await page.getByLabel("本金（元）").fill("12345");
  await expect(page.getByText(/缺少折溢价、费率或有效输入/)).toBeVisible();
  expect(calls).toBe(1);
});

// A local, same-scope legacy network-first worker and its cache namespace.
test("从旧版根作用域升级，保留无关缓存，首次切换后即可断网再联网", async ({
  browser,
}) => {
  const { createServer } = await import("node:http");
  const { readFileSync } = await import("node:fs");
  const legacy = `self.addEventListener("install",e=>e.waitUntil(self.skipWaiting()));
 self.addEventListener("activate",e=>e.waitUntil(self.clients.claim()));
 self.addEventListener("fetch",e=>{
 if(e.request.mode==="navigate")e.respondWith((async()=>{
 const cache=await caches.open("jkc-pwa-v1");
 try{const res=await fetch(e.request);await cache.put("/",res.clone());return res}
 catch{return cache.match("/")}
 })())});`;
  let modern = false,
    requests = 0;
  const server = createServer((req, res) => {
    const path = new URL(req.url!, "http://localhost").pathname;
    if (path.startsWith("/api/")) {
      requests++;
      res
        .writeHead(200, {
          "content-type": "application/json",
          "cache-control": "no-store",
        })
        .end(JSON.stringify({ code: 0, data: [], meta: { total: 0 } }));
      return;
    }
    if (path === "/sw.js") {
      res
        .writeHead(200, {
          "content-type": "application/javascript",
          "cache-control": "no-cache",
        })
        .end(modern ? readFileSync("dist/sw.js") : legacy);
      return;
    }
    if (!modern && path === "/") {
      res
        .writeHead(200, { "content-type": "text/html;charset=utf-8" })
        .end(
          '<p>合成旧版首页</p><script>navigator.serviceWorker.register("/sw.js",{scope:"/",updateViaCache:"none"})</script>',
        );
      return;
    }
    if (path === "/" || /^\/assets\/[\w.-]+$/.test(path)) {
      res
        .writeHead(200, {
          "content-type":
            path === "/"
              ? "text/html;charset=utf-8"
              : path.endsWith(".css")
                ? "text/css"
                : "application/javascript",
        })
        .end(readFileSync("dist" + (path === "/" ? "/index.html" : path)));
      return;
    }
    res.writeHead(404).end();
  });
  await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
  const context = await browser.newContext({ serviceWorkers: "allow" });
  try {
    const addr = server.address();
    if (!addr || typeof addr === "string") throw Error();
    const root = "http://127.0.0.1:" + addr.port + "/";
    const page = await context.newPage();
    await page.goto(root);
    await page.evaluate(async () => {
      await navigator.serviceWorker.ready;
      await caches.open("keep-other-app");
      await caches.open("jkc-web-static-v1");
      localStorage.setItem("lof_favorites", "[]");
      sessionStorage.setItem("jkc_next_agreed", "yes");
    });
    await page.waitForFunction(() => !!navigator.serviceWorker.controller);
    await page.reload();
    await context.setOffline(true);
    await page.reload();
    await expect(page.getByText("合成旧版首页")).toBeVisible();
    modern = true;
    await context.setOffline(false);
    await page.reload();
    await expect(
      page.getByRole("heading", { name: /折溢价监控/ }),
    ).toBeVisible();
    await page.evaluate(async () => {
      await (await navigator.serviceWorker.ready).update();
    });
    await expect
      .poll(() => page.evaluate(async () => (await caches.keys()).sort()))
      .toEqual(["jkc-web-static-v2", "keep-other-app"]);
    await context.setOffline(true);
    await page.reload();
    await expect(page.getByRole("alert")).toContainText("离线");
    const count = requests;
    await context.setOffline(false);
    await expect.poll(() => requests).toBeGreaterThan(count);
    await expect(page.getByRole("alert")).toHaveCount(0);
    expect(
      await page.evaluate(async () => {
        const keys = await (await caches.open("jkc-web-static-v2")).keys();
        return keys.some((k) => k.url.includes("/api/"));
      }),
    ).toBe(false);
  } finally {
    await context.close();
    server.closeAllConnections();
    await new Promise<void>((done) => server.close(() => done()));
  }
});
test("反馈地址默认新仓，只接受不含账号和参数的公开 HTTPS 链接", async () => {
  const { feedbackLink } = await import("../vite.config");
  expect(feedbackLink("")).toContain("尚未开放");
  expect(feedbackLink()).toContain(
    "https://github.com/Misty-Bridge/jinkuaicha/issues",
  );
  expect(() => feedbackLink("https://github.com/other/other/issues")).toThrow();
  expect(feedbackLink("https://feedback.example.org/contact")).toContain(
    'rel="noreferrer noopener"',
  );
  for (const value of [
    "javascript:void(0)",
    "http://example.org/",
    "https://github.com/",
    "https://localhost/",
    "https://example.org/?personal=1",
    "https://demo@example.org/",
  ])
    expect(() => feedbackLink(value)).toThrow();
});

test("历史图同轴价格、估算断点、单位、触控、键盘、关闭", async ({
  page,
}, info) => {
  await setup(page);
  const phone = info.project.name === "phone";
  if (phone) await page.setViewportSize({ width: 320, height: 660 });
  const data = [5, 6, 7, 8].map((i) => ({
    date: "2026-01-0" + i,
    price: i === 6 ? null : 1 + i / 100,
    nav: 1.04,
    nav_date: "2026-01-05",
    est_nav: 1.05,
    est_nav_time: i === 6 ? null : "2026-01-0" + i + "T06:55:00Z",
    premium_rate: i - 7,
    on_exchange_shares: i * 100,
  }));
  await page.route("**/chart?**", (r) =>
    r.fulfill({ json: { code: 0, data: data.reverse() } }),
  );
  await page.getByText(fund.name).click();
  const chart = page.locator(".trend"),
    dialog = page.getByRole("dialog");
  await expect(chart.locator("[data-series=price] path")).toHaveAttribute(
    "d",
    /M[^ML]+M[^ML]+L/,
  );
  await expect(chart.locator("[data-series=est_nav]")).toHaveCount(0);
  await chart.getByLabel("显示估算").check();
  await expect(chart.locator("[data-series=est_nav] path")).toHaveAttribute(
    "d",
    /M[^ML]+M[^ML]+L/,
  );
  await chart.getByText("放大").click();
  await expect(chart.getByText("还原")).toBeInViewport();
  await expect(chart).toContainText("净值日期 2026-01-05");
  const slider = chart.getByRole("slider");
  const plot = chart.locator(".plot");
  if (phone) await plot.tap({ position: { x: 12, y: 42 } });
  else await plot.hover({ position: { x: 12, y: 42 } });
  await expect(slider).toHaveValue("0");
  await expect(chart.locator(".reading")).toContainText("1.050");
  await expect(chart.locator(".reading")).toContainText("1.0400");
  await expect(chart.locator(".reading")).toContainText("1.0500");
  await expect(chart).toContainText("14:55:00");
  await slider.press("ArrowRight");
  await expect(chart.locator(".reading")).toContainText("估算净值 —");
  await slider.press("End");
  await expect(chart.locator(".reading")).toContainText("1.080");
  await chart.getByRole("button", { name: "折溢价" }).click();
  await expect(chart.locator(".reading")).toContainText("+1.00%");
  await slider.press("Home");
  await expect(chart.locator(".reading")).toContainText("-2.00%");
  await chart.getByRole("button", { name: "场内份额" }).click();
  await expect(chart.locator(".reading")).toContainText("500.00");
  await expect(chart.locator(".reading")).toContainText("万份");
  await chart.getByText("查看每日价格与净值").click();
  await expect(
    chart.locator("tbody tr").nth(2).locator("td").nth(3),
  ).toHaveText("—");
  await axe(page);
  await chart.getByText("还原").click();
  await dialog.evaluate((d) => {
    d.scrollTop = d.scrollHeight;
  });
  expect(await dialog.evaluate((d) => d.scrollWidth <= d.clientWidth)).toBe(
    true,
  );
  const close = dialog.getByRole("button", { name: "关闭", exact: true });
  await expect(close).toBeInViewport({ ratio: 1 });
  await close.click();
  await expect(dialog).toHaveCount(0);
});
test("日线按范围请求、过期响应、空表、HTML 错误与重试", async ({ page }) => {
  await setup(page);
  const ranges: string[] = [];
  let release!: () => void;
  const pending = new Promise<void>((done) => {
    release = done;
  });
  await page.route("**/chart?**", async (r) => {
    const url = new URL(r.request().url());
    const days = url.searchParams.get("days")!;
    ranges.push(days);
    if (days === "90") await pending;
    if (days === "365" && ranges.length === 4)
      return r.fulfill({ contentType: "text/html", body: "<html></html>" });
    const data =
      days === "180"
        ? []
        : [{ date: "2026-01-05", price: 1.44, est_nav: null }];
    await r.fulfill({ json: { code: 0, data } });
  });
  await page.getByText(fund.name).click();
  const chart = page.locator(".trend"),
    range = chart.getByLabel("日线范围");
  await expect(chart.getByRole("img")).toBeVisible();
  await chart.getByLabel("显示估算").check();
  await expect(chart).toContainText("没有带时点");
  await range.selectOption("90");
  await expect.poll(() => ranges.length).toBe(2);
  await range.selectOption("180");
  await expect(chart).toContainText("暂无日线");
  release();
  await expect(chart.getByRole("img")).toHaveCount(0);
  await range.selectOption("365");
  await expect(chart.getByText("重新获取日线")).toBeVisible();
  await chart.getByText("重新获取日线").click();
  await expect(chart.getByRole("img")).toBeVisible();
  expect(ranges).toEqual(["30", "90", "180", "365", "365"]);
});

test("详情资源加载时 Escape 可关闭，迟到的资源不会重开弹窗", async ({
  page,
}) => {
  let release!: () => void;
  const gate = new Promise<void>((resolve) => {
    release = resolve;
  });
  const asset = /\/assets\/detail-[\w-]+\.js$/;
  await page.route(asset, async (route) => {
    await gate;
    await route.continue();
  });
  try {
    await setup(page);
    const ready = page.waitForResponse(asset);
    await page.getByText(fund.name).click();
    await expect(page.getByRole("dialog", { name: "加载详情" })).toBeVisible();
    await page.keyboard.press("Escape");
    await expect(page.locator("dialog[open]")).toHaveCount(0);
    await page.getByText("用户中心").click();
    release();
    await (await ready).finished();
    await expect(page.locator("dialog[open]")).toHaveCount(1);
    await expect(page.getByLabel("邮箱", { exact: true })).toBeVisible();
    await page.keyboard.press("Escape");
    await page.getByText(fund.name).click();
    await expect(page.getByRole("dialog", { name: fund.name })).toBeVisible();
    await page.keyboard.press("Escape");
    await expect(page.locator("dialog[open]")).toHaveCount(0);
  } finally {
    release();
  }
});
