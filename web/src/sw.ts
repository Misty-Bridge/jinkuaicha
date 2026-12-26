/// <reference lib="webworker" />
const worker = self as unknown as ServiceWorkerGlobalScope;
const cacheName = "jkc-web-static-v1";
worker.addEventListener("activate", (e) => e.waitUntil(worker.clients.claim()));
worker.addEventListener("fetch", (e) => {
  const request = e.request;
  const url = new URL(request.url);
  if (
    request.method !== "GET" ||
    url.origin !== worker.location.origin ||
    url.search ||
    request.headers.has("authorization")
  )
    return;
  if (
    !/^\/(?:index\.html|brand(?:-512)?\.png|manifest\.webmanifest|assets\/[\w-]+\.(?:js|css)|pages\/(?:privacy|agreement)\.html)?$/.test(
      url.pathname,
    )
  )
    return;
  e.respondWith(
    (async () => {
      const key = url.pathname === "/index.html" ? "/" : url.pathname;
      try {
        const response = await fetch(request);
        if (
          response.ok &&
          !response.redirected &&
          !response.headers.get("cache-control")?.includes("no-store")
        ) {
          const copy = response.clone();
          try {
            const cache = await caches.open(cacheName);
            await cache.put(key, copy);
            if (key === "/") {
              const body = await response.clone().text();
              for (const entry of await cache.keys()) {
                const path = new URL(entry.url).pathname;
                if (path.startsWith("/assets/") && !body.includes(path))
                  await cache.delete(entry);
              }
            }
          } catch {
            /* storage may be disabled */
          }
        }
        return response;
      } catch {
        const hit = await caches
          .open(cacheName)
          .then((c) => c.match(key))
          .catch(() => undefined);
        return (
          hit ??
          new Response("当前离线，请联网后刷新。", {
            status: 503,
            headers: { "content-type": "text/plain;charset=utf-8" },
          })
        );
      }
    })(),
  );
});
export {};
