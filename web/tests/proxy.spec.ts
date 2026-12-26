import { test, expect } from "@playwright/test";
import { onRequest } from "../functions/api/[[path]]";
test("同源代理显式启用、请求和响应白名单、失败关闭", async () => {
  const original = globalThis.fetch,
    env = { JKC_API_ORIGIN: "https://api.jinkuaicha.com" };
  let called = false;
  try {
    const auth = "Bearer " + crypto.randomUUID();
    const context = {
      request: new Request("https://example.invalid/api/v1/settings?a=1", {
        method: "PUT",
        headers: {
          Authorization: auth,
          Cookie: "synthetic=1",
          "Content-Type": "application/json",
        },
        body: "{}",
      }),
      env,
    };
    globalThis.fetch = async (url, opts) => {
      called = true;
      expect(url).toBe(env.JKC_API_ORIGIN + "/api/v1/settings?a=1");
      expect(opts?.redirect).toBe("manual");
      expect(opts?.method).toBe("PUT");
      const h = new Headers(opts?.headers);
      expect(h.get("authorization") === auth).toBe(true);
      expect(h.has("cookie")).toBe(false);
      expect(h.get("content-type")).toBe("application/json");
      return Response.json(
        { code: 0, data: {} },
        { headers: { "Set-Cookie": "synthetic=1" } },
      );
    };
    for (const origin of ["", env.JKC_API_ORIGIN + ".invalid"]) {
      expect(
        (await onRequest({ ...context, env: { JKC_API_ORIGIN: origin } }))
          .status,
      ).toBe(503);
    }
    expect(called).toBe(false);
    const success = await onRequest(context);
    expect(success.status).toBe(200);
    expect(success.headers.has("set-cookie")).toBe(false);
    expect(success.headers.get("cache-control")).toContain("no-store");
    for (const bad of [
      new Response("<html>"),
      new Response("<html>", {
        headers: { "Content-Type": "application/json" },
      }),
      Response.redirect("https://example.invalid"),
    ]) {
      globalThis.fetch = async () => bad;
      expect((await onRequest(context)).status).toBe(502);
    }
    globalThis.fetch = async () =>
      Response.json({ code: 401, message: "denied" }, { status: 401 });
    expect((await onRequest(context)).status).toBe(401);
  } finally {
    globalThis.fetch = original;
  }
});

test("只允许管理员监控 GET，拒绝流式响应和带查询参数的自选 POST", async () => {
  const env = { JKC_API_ORIGIN: "https://api.jinkuaicha.com" };
  const original = globalThis.fetch;
  let count = 0;
  try {
    globalThis.fetch = async () => {
      count++;
      return new Response("data: x", {
        headers: { "Content-Type": "text/event-stream" },
      });
    };
    const send = (path: string, method = "GET", headers: HeadersInit = {}) =>
      onRequest({
        env,
        request: new Request("https://example.invalid/api/v1/" + path, {
          method,
          headers,
        }),
      });
    expect((await send("admin/monitor")).status).toBe(401);
    expect((await send("admin/monitor", "POST")).status).toBe(405);
    expect((await send("stream")).status).toBe(404);
    expect((await send("funds/query?size=1", "POST")).status).toBe(400);
    expect(count).toBe(0);
    expect((await send("health")).status).toBe(502);
    expect(count).toBe(1);
  } finally {
    globalThis.fetch = original;
  }
});

test("Pages 登录与验证、同源写入和账号边界", async () => {
  const original = globalThis.fetch,
    env = { JKC_API_ORIGIN: "https://api.jinkuaicha.com" };
  const origin = "https://example.invalid",
    token = crypto.randomUUID().replaceAll("-", "").repeat(2);
  const run = (
    path: string,
    method = "GET",
    headers: Record<string, string> = {},
  ) =>
    onRequest({
      env,
      request: new Request(origin + "/api/v1/" + path, { method, headers }),
    });
  let count = 0;
  try {
    globalThis.fetch = async (url, opts) => {
      count++;
      const h = new Headers(opts?.headers);
      expect(h.has("cookie") || h.has("x-jkc-session")).toBe(false);
      const user = { id: "demo", email: "demo@example.invalid" };
      if (/login|verify/.test(String(url)))
        return Response.json({
          code: 0,
          data: {
            token,
            user,
            expires_at: new Date(Date.now() + 90000000).toISOString(),
          },
        });
      expect(h.get("authorization") === "Bearer " + token).toBe(true);
      return Response.json({ code: 0, data: user });
    };
    for (const path of ["auth/login", "auth/verify"]) {
      const res = await run(path, "POST", { origin });
      expect(res.status).toBe(200);
      const set = res.headers.get("set-cookie")!;
      expect(
        set.startsWith("__Host-jkc=") &&
          set.includes("Secure") &&
          set.includes("HttpOnly") &&
          set.includes("SameSite=Strict") &&
          !set.includes("Domain") &&
          set.includes("Path=/"),
      ).toBe(true);
      expect(Number(/Max-Age=(\d+)/.exec(set)?.[1])).toBeLessThanOrEqual(86400);
      const cookie = set.split(";")[0]!,
        data = await res.json();
      expect(JSON.stringify(data).includes(token)).toBe(false);
      const who = await run("auth/me", "GET", { cookie });
      expect((await who.json()).data.session_id === data.data.session_id).toBe(
        true,
      );
      const h = {
        cookie,
        origin,
        "x-jkc-session": data.data.session_id as string,
      };
      const before = count;
      expect(
        (
          await run("settings", "PUT", {
            ...h,
            origin: "https://other.invalid",
          })
        ).status,
      ).toBe(403);
      expect((await run("auth/login", "POST")).status).toBe(403);
      expect(
        (
          await run("settings", "PUT", {
            ...h,
            "x-jkc-session": crypto.randomUUID(),
          })
        ).status,
      ).toBe(401);
      expect(
        (await run("auth/me", "GET", { cookie: cookie + "; " + cookie }))
          .status,
      ).toBe(401);
      expect(count).toBe(before);
      expect((await run("settings", "PUT", h)).status).toBe(200);
      for (const action of ["logout", "password", "close"]) {
        const end = await run("auth/" + action, "POST", h);
        expect(end.headers.get("set-cookie")?.includes("Max-Age=0")).toBe(true);
      }
    }
  } finally {
    globalThis.fetch = original;
  }
});
test("浏览器同源 Cookie 刷新、断线、跨标签退出和撤销", async ({
  page,
  context,
  baseURL,
}) => {
  const origin = "https://account.invalid",
    env = { JKC_API_ORIGIN: "https://api.jinkuaicha.com" };
  const token = crypto.randomUUID().replaceAll("-", "").repeat(2),
    user = {
      id: "demo",
      email: "account@example.invalid",
      nickname: "合成资料",
      role: "user",
      has_avatar: false,
    };
  const original = globalThis.fetch;
  let valid = false,
    restores = 0,
    leaks = 0;
  try {
    globalThis.fetch = async (url, opts) => {
      const path = new URL(String(url)).pathname.substring(8);
      const ok = (data: unknown) => Response.json({ code: 0, data });
      if (path === "funds") return ok([]);
      if (path === "auth/login") {
        valid = true;
        return ok({
          user,
          token,
          expires_at: new Date(Date.now() + 600000).toISOString(),
        });
      }
      if (
        !valid ||
        new Headers(opts?.headers).get("authorization") !== "Bearer " + token
      )
        return Response.json({ code: 401 }, { status: 401 });
      if (path === "auth/me") {
        restores++;
        return ok(user);
      }
      if (path === "watchlist") return ok([]);
      if (path === "settings")
        return ok({
          dark_mode: "light",
          default_page: "lof",
          page_size: 50,
          show_suspended: false,
          columns_config: null,
        });
      if (path === "auth/logout") {
        valid = false;
        return ok({ logged_out: true });
      }
      return Response.json({ code: 404 }, { status: 404 });
    };
    await context.route("**/*", async (route) => {
      const req = route.request(),
        url = new URL(req.url());
      if (url.origin !== origin) {
        leaks++;
        return route.abort();
      }
      if (!url.pathname.startsWith("/api/"))
        return route.fulfill({
          response: await context.request.get(baseURL + url.pathname),
        });
      const headers = await req.allHeaders();
      if (headers.authorization || url.search.includes(token)) leaks++;
      const response = await onRequest({
        env,
        request: new Request(req.url(), {
          method: req.method(),
          headers,
          body: req.postData(),
        }),
      });
      const body = await response.text();
      if (body.includes(token)) leaks++;
      await route.fulfill({
        status: response.status,
        headers: Object.fromEntries(response.headers),
        body,
      });
    });
    await context.addInitScript(() =>
      sessionStorage.setItem("jkc_next_agreed", "yes"),
    );
    await page.goto(origin);
    async function sign() {
      await page.getByText("用户中心").click();
      await page.getByLabel("邮箱", { exact: true }).fill(user.email);
      await page.getByLabel("密码", { exact: true }).fill(crypto.randomUUID());
      await page.getByRole("button", { name: "登录", exact: true }).click();
      await expect(page.getByText("我的账户")).toBeVisible();
    }
    await sign();
    await page.reload();
    await expect(page.getByText("我的账户")).toBeVisible();
    expect(restores).toBeGreaterThan(0);
    expect(
      await page.evaluate(
        () =>
          document.cookie.length === 0 &&
          !JSON.stringify([localStorage, sessionStorage]).includes(
            "account@example.invalid",
          ),
      ),
    ).toBe(true);
    const second = await context.newPage();
    await second.goto(origin);
    await expect(second.getByText("我的账户")).toBeVisible();
    await page.getByText("我的账户").click();
    await expect(page.getByText(/会话有效期内/)).toBeVisible();
    await context.setOffline(true);
    await expect(page.getByText(/会话有效期内/)).toHaveCount(0);
    await expect(page.getByText("我的账户")).toHaveCount(0);
    await context.setOffline(false);
    await expect(page.getByText("退出登录")).toBeVisible();
    await page.getByText("退出登录").click();
    await expect(second.getByText("用户中心")).toBeVisible();
    await second.reload();
    await expect(second.getByText("用户中心")).toBeVisible();
    await sign();
    valid = false;
    const rejected = page.waitForResponse(
      (r) => r.url() === origin + "/api/v1/auth/me" && r.status() === 401,
    );
    await page.reload();
    await rejected;
    await expect(page.getByText("用户中心")).toBeVisible();
    expect(leaks).toBe(0);
  } finally {
    await context.unrouteAll({ behavior: "wait" });
    globalThis.fetch = original;
  }
});

test("仅退出兼容已核实的空 POST 流，拒绝伪空、非 JSON 与其他空流", async () => {
  const original = globalThis.fetch,
    env = { JKC_API_ORIGIN: "https://api.jinkuaicha.com" };
  const origin = "https://account.invalid";
  let count = 0;
  try {
    globalThis.fetch = async (_, options) => {
      count++;
      expect(options?.body).toBeNull();
      return Response.json({ code: 0, data: { logged_out: true } });
    };
    const send = (
      path: string,
      size: number,
      headers: Record<string, string> = {},
    ) =>
      onRequest({
        env,
        request: new Request(origin + "/api/v1/" + path, {
          method: "POST",
          headers: { origin, "Content-Length": "0", ...headers },
          body: new Uint8Array(size),
        }),
      });
    expect((await send("auth/logout", 1)).status).toBe(415);
    expect(
      (
        await send("auth/logout", 1, {
          "Content-Type": "text/plain",
          "Content-Length": "1",
        })
      ).status,
    ).toBe(415);
    expect(
      (await send("auth/logout", 1, { "Content-Length": "1" })).status,
    ).toBe(415);
    expect((await send("auth/login", 0)).status).toBe(415);
    expect(
      (await send("auth/logout", 0, { origin: "https://another.invalid" }))
        .status,
    ).toBe(403);
    expect(count).toBe(0);
    expect((await send("auth/logout", 0)).status).toBe(200);
    expect(count).toBe(1);
  } finally {
    globalThis.fetch = original;
  }
});
