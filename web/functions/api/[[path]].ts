type Context = {
  request: Request;
  env: {
    JKC_API_ORIGIN?: string;
    JKC_ACCOUNT_MODE?: string;
    JKC_ACCOUNT_FEATURES?: string;
  };
};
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

const cookieName = "__Host-jkc";
const attributes = "; Path=/; Secure; HttpOnly; SameSite=Strict";
function readSession(request: Request) {
  const items = (request.headers.get("cookie") ?? "")
    .split(";")
    .map((v) => v.trim())
    .filter((v) => v.startsWith(cookieName + "="));
  if (items.length !== 1) return;
  const parts = /^([0-9a-f]{64})\.([0-9]{13})\.([a-f0-9-]{36})$/.exec(
    items[0]!.slice(cookieName.length + 1),
  );
  if (!parts || Number(parts[2]) <= Date.now()) return;
  return { token: parts[1]!, end: Number(parts[2]), id: parts[3]! };
}
function expire(response: Response) {
  response.headers.set("Set-Cookie", cookieName + "=; Max-Age=0" + attributes);
  return response;
}
export async function onRequest({ request, env }: Context): Promise<Response> {
  const origin = env.JKC_API_ORIGIN;
  if (origin !== "https://api.jinkuaicha.com") return failure(503);
  const { pathname, search } = new URL(request.url);

  if (pathname === "/api/v1/auth/capabilities") {
    if (request.method !== "GET" || search) return failure(405);
    const mode =
      env.JKC_ACCOUNT_MODE === "accounts"
        ? "accounts"
        : env.JKC_ACCOUNT_MODE === "off"
          ? "off"
          : "identity";
    const flags =
      mode === "accounts"
        ? new Set(env.JKC_ACCOUNT_FEATURES?.split(",").map((x) => x.trim()))
        : new Set<string>();
    return Response.json(
      {
        code: 0,
        data: {
          mode,
          registration: flags.has("registration"),
          recovery: flags.has("recovery"),
          avatars: flags.has("avatars"),
          management: flags.has("management"),
          rules: flags.has("rules"),
        },
      },
      { headers },
    );
  }
  const monitor = pathname === "/api/v1/admin/monitor";
  if (monitor && (request.method !== "GET" || search)) return failure(405);
  const url = new URL(request.url);
  const authFlow =
    /^\/api\/v1\/auth\/(login|register|verify|reset|recover)$/.test(pathname);
  const privatePath =
    /^\/api\/v1\/(auth|watchlist|settings|alerts|formulas|admin)(\/|$)/.test(
      pathname,
    );
  const cookie = privatePath && !authFlow ? readSession(request) : undefined;
  const bearer = request.headers.get("authorization");
  const tag = request.headers.get("X-JKC-Session");
  const me = pathname === "/api/v1/auth/me" && request.method === "GET";
  const write = !["GET", "HEAD", "OPTIONS"].includes(request.method);
  const source = request.headers.get("origin");
  if (privatePath && url.protocol !== "https:") return failure(403);
  if (
    privatePath &&
    write &&
    source !== url.origin &&
    (source !== null || cookie || authFlow || !bearer)
  )
    return failure(403);
  if (
    privatePath &&
    request.headers.has("sec-fetch-site") &&
    request.headers.get("sec-fetch-site") !== "same-origin"
  )
    return failure(403);
  if (cookie && (bearer || ((tag || !me) && tag !== cookie.id)))
    return failure(401);
  if (!cookie && (tag || (me && !bearer))) return failure(401);
  const logout =
    cookie && pathname === "/api/v1/auth/logout" && request.method === "POST";
  if (
    pathname.startsWith("/api/v1/admin/") &&
    !cookie &&
    !bearer?.startsWith("Bearer ")
  )
    return failure(401);
  if (
    pathname === "/api/v1/funds/query" &&
    (request.method !== "POST" || search)
  )
    return failure(400);
  if (
    !monitor &&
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
  if (cookie) pass.set("Authorization", "Bearer " + cookie.token);
  const avatar = pathname === "/api/v1/auth/avatar";

  let body = !["GET", "HEAD"].includes(method) ? request.body : null;
  // workerd can expose a zero-length POST as a stream instead of null.
  // Only logout has an empty POST contract. Verify the actual bytes too.
  if (
    body &&
    method === "POST" &&
    pathname === "/api/v1/auth/logout" &&
    !pass.has("Content-Type") &&
    request.headers.get("Content-Length") === "0" &&
    !request.headers.has("Transfer-Encoding")
  ) {
    const reader = body.getReader();
    try {
      for (;;) {
        const part = await reader.read();
        if (part.done) break;
        if (part.value.byteLength) return failure(415);
      }
      body = null;
    } catch {
      return failure(400);
    } finally {
      reader.releaseLock();
    }
  }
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
    const invalid = () => (logout ? expire(failure(502)) : failure(502));
    const { status } = response;
    if (status < 200 || (status >= 300 && status < 400)) return invalid();
    const type = response.headers
      .get("content-type")
      ?.split(";")[0]
      ?.trim()
      .toLowerCase();
    const png =
      avatar && method === "GET" && response.ok && type === "image/png";
    if (!png && type !== "application/json") return invalid();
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
      return invalid();

    if (
      "data" in json &&
      json.data &&
      typeof json.data === "object" &&
      "token" in json.data &&
      !authFlow
    )
      return failure(502);
    const result = Response.json(json, { status, headers: output });
    if (logout) return expire(result);
    if (response.ok && json.code === 0 && "data" in json) {
      const data = json.data;
      if (authFlow && data && typeof data === "object" && "token" in data) {
        if (
          !/^\/api\/v1\/auth\/(login|verify|register)$/.test(pathname) ||
          method !== "POST" ||
          typeof data.token !== "string" ||
          !/^[0-9a-f]{64}$/.test(data.token) ||
          !("user" in data) ||
          !data.user ||
          !("expires_at" in data) ||
          typeof data.expires_at !== "string"
        )
          return failure(502);
        const end = Math.min(
          Date.parse(data.expires_at),
          Date.now() + 86400000,
        );
        const seconds = Math.floor((end - Date.now()) / 1000);
        if (!Number.isFinite(seconds) || seconds < 1) return failure(502);
        const id = crypto.randomUUID();
        const reply = Response.json(
          {
            code: 0,
            data: {
              user: data.user,
              expires_at: new Date(end).toISOString(),
              session_id: id,
            },
          },
          { status, headers: output },
        );
        reply.headers.set(
          "Set-Cookie",
          cookieName +
            "=" +
            data.token +
            "." +
            end +
            "." +
            id +
            "; Max-Age=" +
            seconds +
            attributes,
        );
        return reply;
      }
      if (cookie && me && data && typeof data === "object")
        return Response.json(
          {
            code: 0,
            data: {
              ...data,
              session_id: cookie.id,
              expires_at: new Date(cookie.end).toISOString(),
            },
          },
          { status, headers: output },
        );
      if (
        /^\/api\/v1\/auth\/(password|close|reset)$/.test(pathname) &&
        method === "POST"
      )
        return expire(result);
    }
    if (
      "data" in json &&
      json.data &&
      typeof json.data === "object" &&
      "token" in json.data
    )
      return failure(502);
    return result;
  } catch {
    return logout ? expire(failure(502)) : failure(502);
  }
}
