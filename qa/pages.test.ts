import test from "node:test";
import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { pages } from "./pages.ts";

const base = "http://127.0.0.1:5173/api/v1/";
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
