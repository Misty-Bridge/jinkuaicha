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
