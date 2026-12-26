import { createHash } from "node:crypto";
import { test, expect } from "@playwright/test";
import { verify, page as paginate } from "../src/closing";
const day = 86400000;
const close = Math.floor((Date.now() - 7 * 3600000) / day) * day + 7 * 3600000;
const date = new Date(close).toISOString().slice(0, 10);
const sample = {
  code: "000001",
  name: "合成收盘测试",
  market: "SH",
  fund_type: null,
  trade_date: date,
  nav_date: date,
  price: 1.1,
  nav: 1,
  premium_rate: 10,
  avg_premium_3d: null,
  amount: 13000,
  volume: 450,
  change_pct: null,
  turnover_rate: 0.1,
  is_suspended: false,
  can_purchase: null,
  state: "current",
};
const file = {
  version: "jkc-closing-v1",
  source: "local_closing",
  expected_close: date,
  generated_at: new Date(close).toISOString(),
  expires_at: new Date(close + 4 * day).toISOString(),
  lof: [sample],
  etf: [{ ...sample, code: "000002" }],
};
const raw = JSON.stringify(file);
const digest = (s: string) => createHash("sha256").update(s).digest("hex");
function check(s: string, pin = digest(s), now = Date.now()) {
  return verify(
    new Response(s, { headers: { "Content-Type": "application/json" } }),
    pin,
    now,
  );
}
test("收盘契约拒绝篡改、错误状态、过期、截断、未知板块与敏感字段", async () => {
  const accepted = await check(raw);
  expect(accepted.file.lof).toHaveLength(1);
  await expect(check(raw, digest(raw), close + 4 * day)).rejects.toThrow(
    "过期",
  );
  await expect(check(raw.slice(0, -1))).rejects.toThrow("校验");
  await expect(check(raw.replace("合成", "改动"), digest(raw))).rejects.toThrow(
    "校验",
  );
  for (const bad of [
    { source: "synthetic" },
    { etf: [] },
    { unknown: [] },
    { lof: [sample, sample] },
    { generated_at: new Date(Date.now() + day).toISOString() },
    ...[
      { state: "other" },
      { state: "missing" },
      { email: null },
      { price: 0 },
      { premium_rate: 11 },
      { name: "" },
      { trade_date: "1999-01-01" },
    ].map((fields) => ({ lof: [{ ...sample, ...fields }] })),
  ]) {
    await expect(check(JSON.stringify({ ...file, ...bad }))).rejects.toThrow();
  }
  const rows = [
    sample,
    {
      ...sample,
      code: "000003",
      state: "missing",
      price: null,
      premium_rate: null,
    },
    {
      ...sample,
      code: "000004",
      state: "stale",
      trade_date: "2000-01-01",
      nav_date: "2000-01-01",
    },
  ];
  const { file: partial } = await check(JSON.stringify({ ...file, lof: rows }));
  const result = paginate(partial, "filter_mode=lof&page=1&size=50");
  expect(result.closing?.excluded).toBe(2);
  expect(result.meta.total).toBe(1);
  expect(() => paginate(partial, "filter_mode=wrong")).toThrow();
});
test("默认禁用后备，接口失败不请求文件", async ({ page }) => {
  let reads = 0;
  await page.route("**/api/v1/**", (r) => r.fulfill({ status: 503 }));
  page.on("request", (r) => {
    if (r.url().includes("/snapshots/")) reads++;
  });
  await page.goto("/");
  await page.getByText("同意并进入").click();
  await expect(page.getByRole("alert")).toContainText("服务暂不可用");
  expect(reads).toBe(0);
});
test("启用后在线优先，失败展示已核验收盘文件，断网读公开缓存，恢复后清除降级", async ({
  page,
  baseURL,
}) => {
  test.setTimeout(150000);
  const { build } = await import("vite");
  const bundle = await build({
    logLevel: "silent",
    configLoader: "runner",
    define: { __CLOSING_PIN__: JSON.stringify(digest(raw)) },
    build: { write: false },
  });
  if (!("output" in bundle)) throw Error("expected build");
  const assets = new Map(
    bundle.output.map((f) => [
      "/" + f.fileName,
      f.type === "chunk" ? f.code : f.source,
    ]),
  );
  let online = true,
    reads = 0,
    broken = false,
    external = 0;
  const events: string[] = [];
  await page.route("**/*", (r) => {
    const req = r.request(),
      u = new URL(req.url());
    if (u.origin !== baseURL) {
      external++;
      return r.abort();
    }
    const path = u.pathname === "/" ? "/index.html" : u.pathname;
    const asset = assets.get(path);
    if (asset)
      return r.fulfill({
        body: typeof asset === "string" ? asset : Buffer.from(asset),
        contentType: path.endsWith(".js")
          ? "text/javascript"
          : path.endsWith(".css")
            ? "text/css"
            : "text/html",
      });
    if (path === "/api/v1/funds") {
      events.push("api");
      return online
        ? r.fulfill({
            json: {
              code: 0,
              data: [{ ...sample, name: "合成在线行情" }],
              meta: { data_type: "realtime", total: 1 },
            },
          })
        : r.fulfill({ status: 503 });
    }
    if (path === "/snapshots/closing.json") {
      events.push("file");
      reads++;
      expect(u.search).toBe("");
      expect(req.headers().authorization).toBeUndefined();
      expect(req.headers().cookie).toBeUndefined();
      if (broken) return r.abort();
      return r.fulfill({ contentType: "application/json", body: raw });
    }
    return r.abort();
  });
  await page.goto("/");
  await page.getByText("同意并进入").click();
  await expect(page.getByText("合成在线行情")).toBeVisible();
  expect(reads).toBe(0);
  online = false;
  await page.getByRole("button", { name: "刷新" }).click();
  await expect(page.locator(".backup")).toContainText("收盘快照");
  await expect(page.locator(".backup")).toContainText(date);
  await expect(page.getByLabel("净值口径")).toBeDisabled();
  await expect(page.getByText("合成收盘测试")).toBeVisible();
  expect(events).toEqual(["api", "api", "file"]);
  const cached = await page.evaluate(async () => {
    const c = await caches.open("jkc-public-closing-v1");
    return (await c.match("/snapshots/closing.json"))?.text();
  });
  expect(cached === raw).toBe(true);
  broken = true;
  await page.getByText("重试在线行情").click();
  await expect.poll(() => reads).toBe(2);
  await expect(page.getByRole("button", { name: "刷新" })).toBeEnabled();
  await page.getByText("合成收盘测试").click();
  await expect(page.getByRole("dialog")).toContainText("无法确认实时估值");
  await page.keyboard.press("Escape");
  online = true;
  await page.getByText("重试在线行情").click();
  await expect(page.getByText("合成在线行情")).toBeVisible();
  await expect(page.locator(".backup")).toHaveCount(0);
  await expect(page.getByLabel("净值口径")).toBeEnabled();
  expect(reads).toBe(2);
  expect(external).toBe(0);
});
