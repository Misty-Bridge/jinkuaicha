import { expect, test, type Page } from "@playwright/test";

async function board(page: Page, failOnce = false) {
  let version = 1;
  const second: number[] = [];
  await page.addInitScript(() =>
    Object.defineProperty(navigator, "connection", {
      value: { effectiveType: "4g", saveData: false },
    }),
  );
  await page.route("**/api/v1/**", (route) => {
    const url = new URL(route.request().url());
    if (url.pathname.endsWith("/auth/capabilities"))
      return route.fulfill({
        json: {
          code: 0,
          data: {
            mode: "off",
            registration: false,
            recovery: false,
            avatars: false,
            management: false,
            rules: false,
          },
        },
      });
    if (!url.pathname.endsWith("/funds")) return route.fulfill({ status: 401 });
    const n = Number(url.searchParams.get("page"));
    if (n === 2) {
      second.push(version);
      if (failOnce && second.length === 1)
        return route.fulfill({ status: 503 });
    }
    const data = Array.from({ length: 50 }, (_, i) => {
      const code = String((n - 1) * 50 + i + 1).padStart(6, "0");
      return {
        code,
        name: "合成" + version + "期" + code,
        market: "SH",
        price: 1.1,
        nav: 1,
        premium_rate: 10,
      };
    });
    return route.fulfill({ json: { code: 0, data, meta: { total: 100 } } });
  });
  const prefetch = page.waitForResponse((r) => {
    const url = new URL(r.url());
    return (
      url.pathname === "/api/v1/funds" && url.searchParams.get("page") === "2"
    );
  });
  await page.goto("/#/lof");
  await page.getByRole("button", { name: "同意并进入" }).click();
  const first = page.locator(".name").first();
  await expect(first).toContainText("合成1期000001");
  const result = await prefetch;
  expect(result.status()).toBe(failOnce ? 503 : 200);
  await result.finished();
  await expect.poll(() => second.length).toBe(1);
  return {
    first,
    second,
    bump() {
      version++;
    },
  };
}
test("失败的预取不影响当前页，翻页重新取数", async ({ page }) => {
  const { first, second } = await board(page, true);
  await expect(first).toContainText("合成1期000001");
  await page.getByRole("button", { name: "下一页" }).click();
  await expect(first).toContainText("合成1期000051");
  expect(second).toEqual([1, 1]);
});
test("手动更新使已预取的下一页失效", async ({ page }) => {
  const { first, second, bump } = await board(page);
  bump();
  await page.getByRole("button", { name: "刷新", exact: true }).click();
  await expect(first).toContainText("合成2期000001");
  await page.getByRole("button", { name: "下一页" }).click();
  await expect(first).toContainText("合成2期000051");
  expect(second.at(-1)).toBe(2);
});
test("320 像素宽度首屏及预取命中后不出现页面横向溢出", async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 720 });
  const { first, second } = await board(page);
  const fits = () =>
    page.evaluate(() => document.documentElement.scrollWidth <= innerWidth);
  expect(await fits()).toBe(true);
  await page.getByRole("button", { name: "下一页" }).click();
  await expect(first).toContainText("合成1期000051");
  expect(await fits()).toBe(true);
  expect(second).toEqual([1]);
});
