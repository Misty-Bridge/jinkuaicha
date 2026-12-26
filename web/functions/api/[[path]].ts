type Context = { request: Request; env: { JKC_API_ORIGIN?: string } };
const methods = ["GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"];
const headers = {
  "Cache-Control": "private, no-store",
  "X-Content-Type-Options": "nosniff",
};
function failure(status: number) {
  return Response.json(
    { code: status, message: "接口暂不可用" },
    { status, headers },
  );
}
export async function onRequest({ request, env }: Context): Promise<Response> {
  const origin = env.JKC_API_ORIGIN;
  if (origin !== "https://api.jinkuaicha.com") return failure(503);
  const { pathname, search } = new URL(request.url);
  if (
    !/^\/api\/v1\/admin\/users(?:\/[0-9a-fA-F-]{36})?$/.test(pathname) &&
    !/^\/api\/v1\/(funds|auth|watchlist|settings|alerts|formulas|assets|data|health)(\/[a-zA-Z0-9_-]+)*\/?$/.test(
      pathname,
    )
  )
    return failure(404);
  const method = request.method;
  if (method === "OPTIONS")
    return new Response(null, {
      status: 204,
      headers: { ...headers, Allow: methods.join(", ") },
    });
  if (!methods.includes(method)) return failure(405);
  const pass = new Headers();
  for (const key of ["Authorization", "Content-Type", "Accept"]) {
    const value = request.headers.get(key);
    if (value) pass.set(key, value);
  }
  const avatar = pathname === "/api/v1/auth/avatar";
  const body = !["GET", "HEAD"].includes(method) ? request.body : null;
  if (
    body &&
    pass.get("Content-Type")?.split(";")[0]?.trim().toLowerCase() !==
      (avatar ? "image/png" : "application/json")
  )
    return failure(415);
  try {
    const options: RequestInit & { duplex?: "half" } = {
      method,
      headers: pass,
      body,
      redirect: "manual",
      cache: "no-store",
      signal: AbortSignal.timeout(14000),
    };
    if (body) options.duplex = "half";
    const response = await fetch(origin + pathname + search, options);
    const { status } = response;
    if (status < 200 || (status >= 300 && status < 400)) return failure(502);
    const type = response.headers
      .get("content-type")
      ?.split(";")[0]
      ?.trim()
      .toLowerCase();
    const png =
      avatar && method === "GET" && response.ok && type === "image/png";
    if (!png && type !== "application/json") return failure(502);
    const output = {
      ...headers,
      "Content-Type": png ? "image/png" : "application/json; charset=utf-8",
    };
    if (method === "HEAD")
      return new Response(null, { status, headers: output });
    if (png) return new Response(response.body, { status, headers: output });
    const json: unknown = await response.json();
    if (
      typeof json !== "object" ||
      !json ||
      !("code" in json) ||
      typeof json.code !== "number" ||
      (response.ok && json.code === 0 && !("data" in json))
    )
      return failure(502);
    return Response.json(json, { status, headers: output });
  } catch {
    return failure(502);
  }
}
