/// <reference lib="webworker" />
const worker = self as unknown as ServiceWorkerGlobalScope;
const cacheName = "jkc-web-static-v2";
// "/" is the last fully cached entry point. "/index.html" retains one prior
// generation for tabs opened before a deploy. Both browser URLs use "/".
const previous = "/index.html";
const mime = (path: string) =>
  path.endsWith(".css")
    ? /^text\/css\b/i
    : /^(?:application|text)\/javascript\b/i;
function usable(r: Response | undefined, type: RegExp): r is Response {
  return (
    !!r &&
    r.status === 200 &&
    !r.redirected &&
    type.test(r.headers.get("content-type") ?? "") &&
    !/no-store|private/i.test(r.headers.get("cache-control") ?? "")
  );
}
async function assets(home: Response | undefined) {
  if (!usable(home, /^text\/html\b/i)) return [];
  const names = [
    ...new Set(
      (await home.clone().text()).match(/\/assets\/[\w-]+\.(?:js|css)/g) ?? [],
    ),
  ];
  return names.some((p) => p.endsWith(".js")) &&
    names.some((p) => p.endsWith(".css"))
    ? names
    : [];
}
async function complete(cache: Cache, r: Response | undefined) {
  const names = await assets(r);
  return (
    names.length > 0 &&
    (
      await Promise.all(
        names.map(async (p) => usable(await cache.match(p), mime(p))),
      )
    ).every(Boolean)
  );
}
const load = (path: string) =>
  fetch(path, {
    credentials: "omit",
    // Reuse immutable Vite hashes already fetched by the current navigation.
    cache: path.startsWith("/assets/") ? "force-cache" : "no-store",
    redirect: "error",
    signal: AbortSignal.timeout(12000),
  });
async function refreshShell() {
  const cache = await caches.open(cacheName);
  const old = await cache.match("/");
  try {
    const home = await load("/"),
      names = await assets(home);
    if (!names.length) throw Error("Invalid entry point");
    // Do not publish the HTML until every critical response has been consumed.
    const missing = await Promise.all(
      names.map(async (path) => {
        if (usable(await cache.match(path), mime(path))) return;
        const res = await load(path);
        if (!usable(res, mime(path))) throw Error("Missing asset");
        const bytes = await res.arrayBuffer();
        if (!bytes.byteLength) throw Error("Empty asset");
        return { path, bytes, type: res.headers.get("content-type")! };
      }),
    );
    for (const item of missing)
      if (item)
        await cache.put(
          item.path,
          new Response(item.bytes, { headers: { "content-type": item.type } }),
        );
    const last = await assets(old);
    if (old && last.join() !== names.join() && (await complete(cache, old)))
      await cache.put(previous, old.clone());
    await cache.put("/", home.clone());
    const keep = new Set([
      ...names,
      ...(await assets(await cache.match(previous))),
    ]);
    for (const req of await cache.keys()) {
      const u = new URL(req.url);
      if (
        u.origin === worker.location.origin &&
        !u.search &&
        /^\/assets\/[\w-]+\.(?:js|css)$/.test(u.pathname) &&
        !keep.has(u.pathname)
      )
        await cache.delete(req).catch(() => false);
    }
    return home;
  } catch (e) {
    if (old && (await complete(cache, old))) return old;
    const prior = await cache.match(previous);
    if (prior && (await complete(cache, prior))) return prior;
    throw e;
  }
}
let pending: Promise<Response> | undefined;
async function readyShell() {
  pending ??= refreshShell().finally(() => {
    pending = undefined;
  });
  return (await pending).clone();
}
worker.addEventListener("install", (e) =>
  e.waitUntil(readyShell().then(() => worker.skipWaiting())),
);
worker.addEventListener("activate", (e) =>
  e.waitUntil(
    (async () => {
      for (const name of await caches.keys())
        if (/^jkc-pwa-v\d+$/.test(name) || name === "jkc-web-static-v1")
          await caches.delete(name);
      await worker.clients.claim();
    })(),
  ),
);
const offline = () =>
  new Response("当前离线，请联网后刷新。", {
    status: 503,
    headers: { "content-type": "text/plain;charset=utf-8" },
  });
worker.addEventListener("fetch", (e) => {
  const request = e.request,
    u = new URL(request.url);
  if (
    request.method !== "GET" ||
    u.origin !== worker.location.origin ||
    u.search ||
    request.headers.has("authorization") ||
    request.headers.has("x-jkc-session")
  )
    return;
  const p = u.pathname;
  if (p === "/" || p === "/index.html") {
    e.respondWith(readyShell().catch(() => fetch(request).catch(offline)));
    return;
  }
  if (
    !/^\/(?:brand(?:-512)?\.png|manifest\.webmanifest|assets\/[\w-]+\.(?:js|css)|pages\/(?:privacy|agreement)(?:\.html)?)$/.test(
      p,
    )
  )
    return;
  e.respondWith(
    (async () => {
      const cache = await caches.open(cacheName).catch(() => undefined);
      const hit = await cache?.match(p);
      // Vite filenames contain the content hash. Serve only validated assets.
      if (p.startsWith("/assets/")) {
        if (usable(hit, mime(p))) return hit;
        return fetch(request).catch(offline);
      }
      try {
        const r = await fetch(request);
        const type = p.endsWith(".png")
          ? /^image\/png\b/i
          : p.endsWith(".webmanifest")
            ? /^application\/(manifest\+)?json\b/i
            : /^text\/html\b/i;
        if (usable(r, type)) await cache?.put(p, r.clone()).catch(() => {});
        return r;
      } catch {
        return hit ?? offline();
      }
    })(),
  );
});
export {};
