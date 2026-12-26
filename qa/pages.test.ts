import test from "node:test";
import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { pages } from "./pages.ts";

const base = "https://qa.invalid/api/v1/";
test("Pages requires configured upstream and rejects HTML 200", async () => {
  const request = new Request(base + "health");
  let calls = 0;
  const upstream = async () => {
    calls++;
    return new Response("<!doctype html>", {
      headers: { "Content-Type": "text/html" },
    });
  };
  assert.equal((await pages(upstream, "")(request)).status, 503);
  assert.equal(calls, 0);
  const result = await pages(upstream)(request);
  assert.equal(result.status, 502);
  assert.equal((await result.json()).code, 502);
  assert.equal(calls, 1);
});
test("Pages forwards JSON, query, method and authorization without caching", async () => {
  const auth = "Bearer " + randomUUID();
  for (const method of ["GET", "POST", "PUT", "PATCH", "DELETE"]) {
    const body = ["GET", "DELETE"].includes(method) ? undefined : "{}";
    let passed = false;
    const proxy = pages(async (path, init) => {
      const req = new Request("http://localhost" + path, init);
      passed =
        path === "/api/v1/settings?page=2" &&
        req.method === method &&
        req.headers.get("authorization") === auth &&
        (await req.text()) === (body ?? "");
      return Response.json(
        { code: 401, message: "unauthorized" },
        { status: 401 },
      );
    });
    const res = await proxy(
      new Request(base + "settings?page=2", {
        method,
        body,
        headers: { Authorization: auth, "Content-Type": "application/json" },
      }),
    );
    assert.ok(passed);
    assert.equal(res.status, 401);
    assert.match(res.headers.get("cache-control") ?? "", /no-store/);
  }
});
test("HTTPS Pages session, rotation, stale tab, expiration and sign-out", async () => {
  const site = new URL(base).origin;
  let mode = "active",
    calls = 0;
  const token = randomUUID().replaceAll("-", "").repeat(2);
  const user = { id: randomUUID(), nickname: "QA" };
  const proxy = pages(async (path, init) => {
    calls++;
    const out = (data: unknown) => Response.json({ code: 0, data });
    if (path.endsWith("/login"))
      return out({
        token,
        user,
        expires_at: new Date(
          Date.now() + (mode === "expired" ? -1000 : 36 * 3600000),
        ).toISOString(),
      });
    if (new Headers(init.headers).get("authorization") !== "Bearer " + token)
      return Response.json({ code: 401 }, { status: 401 });
    if (mode === "down") throw Error("synthetic failure");
    if (mode === "disabled")
      return Response.json({ code: 401 }, { status: 401 });
    return path.endsWith("/me") ? out(user) : out({ logged_out: true });
  });
  const req = (
    path: string,
    method = "GET",
    cookie = "",
    tag = "",
    source = site,
  ) =>
    proxy(
      new Request(base + path, {
        method,
        headers: {
          "content-type": "application/json",
          origin: source,
          ...(cookie ? { cookie } : {}),
          ...(tag ? { "X-JKC-Session": tag } : {}),
        },
        body: method === "POST" ? "{}" : undefined,
      }),
    );
  const login = async () => {
    const res = await req("auth/login", "POST");
    assert.equal(res.status, 200);
    const set = res.headers.get("set-cookie") ?? "";
    assert.ok(
      set.startsWith("__Host-jkc=") &&
        ["HttpOnly", "Secure", "SameSite=Strict", "Path=/"].every((x) =>
          set.includes(x),
        ) &&
        !/Domain=/i.test(set),
    );
    const ttl = Number(/Max-Age=(\d+)/.exec(set)?.[1]);
    assert.ok(ttl > 0 && ttl <= 86400);
    const payload = await res.json();
    assert.ok(
      !JSON.stringify(payload).includes(token) && !!payload.data.session_id,
    );
    return { cookie: set.split(";")[0], tag: payload.data.session_id };
  };
  assert.equal((await req("auth/me")).status, 401);
  assert.equal(
    (await req("auth/login", "POST", "", "", "https://other.invalid")).status,
    403,
  );
  assert.equal(calls, 0);
  const first = await login();
  const me = await req("auth/me", "GET", first.cookie);
  const result = await me.json();
  assert.ok(
    result.data.id === user.id &&
      result.data.session_id === first.tag &&
      !JSON.stringify(result).includes(token),
  );
  const second = await login();
  const count = calls;
  assert.equal(
    (await req("watchlist", "POST", second.cookie, first.tag)).status,
    401,
  );
  assert.equal(
    (
      await req(
        "watchlist",
        "POST",
        second.cookie,
        second.tag,
        "https://other.invalid",
      )
    ).status,
    403,
  );
  assert.equal(calls, count);
  mode = "disabled";
  assert.equal((await req("auth/me", "GET", second.cookie)).status, 401);
  mode = "active";
  const clear = async (status: number) => {
    const r = await req("auth/logout", "POST", second.cookie, second.tag);
    assert.equal(r.status, status);
    assert.ok(r.headers.get("set-cookie")?.includes("Max-Age=0"));
    assert.ok(r.headers.get("cache-control")?.includes("no-store"));
  };
  const emptyLogout = await proxy(
    new Request(base + "auth/logout", {
      method: "POST",
      headers: {
        origin: site,
        cookie: second.cookie,
        "X-JKC-Session": second.tag,
        "Content-Length": "0",
      },
      body: new Uint8Array(0),
    }),
  );
  assert.equal(emptyLogout.status, 200, "workerd empty POST logout");
  assert.ok(emptyLogout.headers.get("set-cookie")?.includes("Max-Age=0"));
  assert.ok(emptyLogout.headers.get("cache-control")?.includes("no-store"));
  await clear(200);
  mode = "down";
  await clear(502);
  mode = "expired";
  assert.equal((await req("auth/login", "POST")).status, 502);
});
test("Public feedback links disclose visibility and forbid personal information", async () => {
  const { readFileSync } = await import("node:fs");
  for (const name of ["privacy", "agreement"]) {
    const html = readFileSync(
      new URL("../web/public/pages/" + name + ".html", import.meta.url),
      "utf8",
    );
    const links = Array.from(
      html.matchAll(/<a\b[^>]*\bhref=["']https?:[^>]+>/gi),
      (m) => m[0],
    );
    assert.ok(
      links.length === 1 &&
        links[0].includes(
          'href="https://github.com/Misty-Bridge/jinkuaicha/issues"',
        ) &&
        links[0].includes('rel="noopener noreferrer"'),
      "official public feedback destination",
    );
    const text = html.replace(/<[^>]*>/g, "").replace(/\s+/g, "");
    assert.ok(
      /公开可见.{0,10}请勿.{0,20}个人信息/.test(text) &&
        ["密码", "验证码", "邮箱", "另行核实身份"].every((t) =>
          text.includes(t),
        ),
      "public visibility and separate identity verification",
    );
    assert.ok(
      !/<form\b|mailto:/i.test(html),
      "no account details collected here",
    );
  }
});
test("Pages account modes expose only selected controls locally",async()=>{
 for(const [mode,flags,visible] of [["identity","avatars,rules","identity"],["off","registration","off"],["unknown","rules","identity"],["accounts","avatars, rules","accounts"]]){
 const handler=pages(async()=>{throw Error("capability lookup must stay local")},undefined,mode,flags);
 const reply=await handler(new Request(base+"auth/capabilities"));
 assert.equal(reply.status,200);
 assert.ok(reply.headers.get("cache-control")?.includes("no-store"));
 const {data}=await reply.json();
 assert.equal(data.mode,visible);
 for(const key of ["registration","recovery","avatars","management","rules"])assert.equal(data[key],mode==="accounts"&&["avatars","rules"].includes(key));
 assert.equal((await handler(new Request(base+"auth/capabilities",{method:"POST"}))).status,405);
 }
});
