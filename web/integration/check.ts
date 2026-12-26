import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { join } from "node:path";
import { setTimeout as wait } from "node:timers/promises";
import { preview } from "vite";
import { chromium, expect } from "@playwright/test";

const api = "http://127.0.0.1:18205";
const server = spawn(
  join(process.env.CARGO_TARGET_DIR!, "debug", "jkc-server.exe"),
  [],
  {
    windowsHide: true,
    stdio: "ignore",
    env: {
      ...process.env,
      JKC_BIND: "127.0.0.1:18205",
      JKC_ALLOW_REGISTRATION: "local-test",
      DATABASE_URL:
        "postgresql://postgres@127.0.0.1:55432/jkc_web?sslmode=disable",
    },
  },
);
let web, browser;
try {
  for (let i = 0; i < 60; i++) {
    if (server.exitCode !== null) throw Error("isolated server failed");
    if (
      await fetch(api + "/readyz")
        .then((r) => r.ok)
        .catch(() => false)
    )
      break;
    await wait(300);
  }
  web = await preview({
    preview: {
      proxy: { "/api": api },
      host: "127.0.0.1",
      port: 15205,
      strictPort: true,
    },
  });
  browser = await chromium.launch({ channel: "chrome" });
  for (const width of [1440, 375]) {
    if (
      (process.argv.includes("--phone") && width !== 375) ||
      (process.argv.includes("--desktop") && width !== 1440)
    )
      continue;
    const page = await browser.newPage({ viewport: { width, height: 850 } });
    await page.route("**/*", (r) =>
      new URL(r.request().url()).origin === "http://127.0.0.1:15205"
        ? r.continue()
        : r.abort(),
    );
    await page.route("**/auth/capabilities", (r) =>
      r.fulfill({
        json: {
          code: 0,
          data: {
            mode: "accounts",
            registration: true,
            recovery: false,
            avatars: false,
            management: false,
            rules: true,
          },
        },
      }),
    );
    await page.goto("http://127.0.0.1:15205");
    const click = (name: string) =>
      page.getByRole("button", { name, exact: true }).click({ timeout: 9000 });
    await click("同意并进入");
    await expect(page.locator(".market tbody tr, article.fund")).toHaveCount(
      50,
    );
    await expect(page.locator(".summary b")).toHaveText("103");
    await expect(page.locator(".kpi")).toContainText("溢价 53");

    let invalidRequest = false;
    page.on("request", (req) => {
      const u = new URL(req.url());
      if (
        u.searchParams.has("codes") ||
        (u.pathname.endsWith("/funds/query") &&
          (u.search !== "" || req.method() !== "POST"))
      )
        invalidRequest = true;
    });
    await page.evaluate(() => {
      localStorage.setItem(
        "lof_favorites",
        JSON.stringify(
          Array.from({ length: 180 }, (_, i) => String(i + 1).padStart(6, "0")),
        ),
      );
      window.dispatchEvent(new Event("storage"));
    });
    await page.getByRole("link", { name: "我的自选" }).click();
    await expect(page.locator(".summary b")).toHaveText("180");
    await expect(page.locator(".kpi")).toContainText("溢价 130");
    await expect(page.locator(".name").first()).toContainText("000180");
    await click("折价优先");
    await expect(page.locator(".name").first()).toContainText("000001");
    await click("末页");
    await expect(page.locator(".name")).toHaveCount(30);
    await expect(page.locator(".name").first()).toContainText("000151");
    await page.getByLabel("搜索基金").fill("000178");
    await expect(page.locator(".summary b")).toHaveText("1");
    await expect(page.locator(".name").first()).toContainText("000178");
    expect(invalidRequest).toBe(false);
    await page.evaluate(() => {
      localStorage.removeItem("lof_favorites");
      window.dispatchEvent(new Event("storage"));
    });
    await page.getByRole("link", { name: "LOF 基金" }).click();
    await expect(page.locator(".summary b")).toHaveText("103");
    await click("末页");
    await expect(page.locator(".market tbody tr, article.fund")).toHaveCount(3);
    await page.getByLabel("搜索基金").fill("000091");
    await expect(page.locator(".market tbody tr, article.fund")).toHaveCount(1);
    await page.locator(".name").click();
    await expect(page.getByText("查看每日价格与净值")).toBeVisible();
    const history = page.locator(".trend");
    const query = page.waitForResponse(
      (r) =>
        new URL(r.url()).pathname.endsWith("/funds/000091/chart") &&
        new URL(r.url()).searchParams.get("days") === "365",
    );
    await history.getByLabel("日线范围").selectOption("365");
    const response = await query;
    expect(response.status()).toBe(200);
    const points = (await response.json()).data;
    expect(points.length).toBeGreaterThan(0);
    await history.getByText("查看每日价格与净值").click();
    const latest = history.locator("tbody tr").first();
    await expect(latest).toContainText(points.at(-1).date);
    await expect(history.locator("tbody tr")).toHaveCount(points.length);
    await history.getByRole("button", { name: "场内份额" }).click();
    await expect(history.locator(".reading")).toContainText("万份");
    await history.getByText("查看每日价格与净值").click();

    await page.getByText(/套利测算/).click();
    await click("按确认净值测算");
    await expect(page.getByText(/预计差额/)).toBeVisible();
    // Only synthetic cost vectors enter this loopback test. The UI never sends user costs.
    for (const [capital, commission, minimum] of [
      ["1500", "1.5", "5"],
      ["100", "0", "0"],
      ["777.77", "1.1234", "0"],
      ["100", "0", "4.10"],
    ] as const) {
      await page.getByLabel("本金（元）").fill(capital);
      await page.getByLabel("佣金（万分）").fill(commission);
      await page.getByLabel("最低佣金（元）").fill(minimum);
      const query = new URLSearchParams({
        max_capital: capital,
        commission_rate: commission,
        commission_min: minimum,
      });
      const data = (
        await (await fetch(api + "/api/v1/funds/000091/profit?" + query)).json()
      ).data;
      const rendered = page
        .getByRole("dialog")
        .getByRole("status")
        .filter({ hasText: data.available ? "预计差额" : data.reason });
      await expect(rendered).toBeVisible();
      if (data.available) {
        await expect(rendered).toContainText(
          "预计差额 " +
            data.amount.toLocaleString("zh-CN", {
              minimumFractionDigits: 2,
              maximumFractionDigits: 2,
            }) +
            "元",
        );
        await expect(rendered).toContainText(data.rate.toFixed(4) + "%");
      }
    }
    console.log("Rust profit comparison OK", width);
    await page.getByText(/重仓明细/).click();
    await expect(page.getByText("暂无持仓数据")).toBeVisible();
    await click("关闭");
    await click("用户中心");
    await click("注册");
    const email = randomUUID() + "@example.invalid",
      pw = randomUUID();
    async function credentials() {
      await page.getByLabel("邮箱", { exact: true }).fill(email);
      await page.getByLabel("密码", { exact: true }).fill(pw);
    }
    await credentials();
    await page.getByRole("checkbox").check();
    await click("注册");
    await expect(page.getByText("我的账户")).toBeVisible({ timeout: 15000 });
    await click("加入自选 合成联调91");
    await click("我的账户");
    if (process.argv.includes("--operations")) {
      await click("行情提醒");
      await page.getByLabel("名称", { exact: true }).fill("合成价差");
      await page.getByLabel("基金代码", { exact: true }).fill("000091");
      await page.getByLabel("阈值").fill("3");
      await click("新增提醒");
      await click("暂停");
      await click("开启");
      await click("删除");
      await click("确认删除");
      await expect(page.getByText("暂无记录")).toBeVisible();
      await click("行情提醒");
    }

    if (process.argv.includes("--formula")) {
      await click("公式分组");
      await page.getByLabel("名称", { exact: true }).fill("合成分组");
      await click("新增分组");
      await expect(page.getByText("合成分组", { exact: true })).toBeVisible();
      await click("公式管理");
      await page.getByLabel("名称", { exact: true }).fill("价差");
      await page.getByLabel("所属分组").selectOption({ label: "合成分组" });
      await page.getByLabel("表达式", { exact: true }).fill("close - nav");
      await click("新增公式");
      await click("编辑");
      await page.getByLabel("表达式", { exact: true }).fill("close / nav");
      await click("保存更改");
      await expect(
        page.getByText("close / nav", { exact: true }),
      ).toBeVisible();
      await click("删除");
      await click("确认删除");
      await expect(page.getByText("暂无记录")).toBeVisible();
      await click("公式分组");
      await click("删除");
      await click("确认删除");
      await expect(page.getByText("暂无记录")).toBeVisible();
      await click("公式分组");
    }
    await page.getByLabel("昵称").fill("合成联调");
    await click("保存昵称");
    await expect(page.getByText("昵称已保存")).toBeVisible();
    await page.getByLabel("每页显示").selectOption("20");
    await click("保存偏好");
    await expect(page.getByText("偏好已保存")).toBeVisible();
    await click("退出登录");
    await expect(page.getByText("用户中心")).toBeVisible();
    await click("用户中心");
    await credentials();
    await click("登录");
    await expect(page.getByText("我的账户")).toBeVisible({ timeout: 15000 });
    await page.getByRole("link", { name: "我的自选" }).click();
    await expect(page.locator(".market tbody tr, article.fund")).toHaveCount(1);
    await expect(page.getByLabel("每页条数")).toHaveValue("20");
    await click("取消自选 合成联调91");
    await expect(page.getByText(/点亮基金/)).toBeVisible();
    await click("我的账户");
    await click("退出登录");
    await page.close();
    console.log("Local integration OK", width);
  }
} finally {
  await web?.close();
  await browser?.close();
  server.kill();
}
