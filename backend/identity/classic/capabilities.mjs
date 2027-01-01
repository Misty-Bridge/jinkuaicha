function capabilityReply(tag, data) {
  const marker = "a7-" + tag;
  const healthy = tag === "ok";
  const value = healthy
    ? { code: 0, data }
    : { code: 503, message: "账号服务暂不可用", gateway: marker };
  return new Response(JSON.stringify(value), {
    status: healthy ? 200 : 503,
    headers: {
      ...headers,
      "Content-Type": "application/json; charset=utf-8",
      "X-JKC-Account-Gateway": marker
    }
  });
}
async function liveCapabilities() {
  let stage = "thrown";
  let timer;
  try {
    const control = new AbortController();
    timer = setTimeout(() => control.abort(), 8000);
    const r = await fetch(site.JKC_API_ORIGIN + "/api/v1/auth/capabilities", {
      method: "GET",
      redirect: "manual",
      headers: { Accept: "application/json", "Cache-Control": "no-store", Pragma: "no-cache" },
      signal: control.signal
    });
    stage = "response";
    const type = (r.headers.get("Content-Type") || "").split(";")[0].trim().toLowerCase();
    const kind = type === "application/json" ? "json" : (type === "text/html" || type === "application/xhtml+xml") ? "html" : "other";
    if (r.status !== 200) {
      const status = Number.isInteger(r.status) && r.status >= 100 && r.status <= 599 ? r.status : 0;
      return capabilityReply("http-" + status + "-" + kind);
    }
    if (kind !== "json") return capabilityReply(kind === "html" ? "html" : "content-type");
    stage = "invalid-json";
    const value = await r.json();
    if (!value || typeof value !== "object" || Array.isArray(value) || typeof value.code !== "number")
      return capabilityReply("envelope");
    if (value.code !== 0) return capabilityReply("business");
    const data = value.data;
    if (!data || typeof data !== "object" || Array.isArray(data)) return capabilityReply("data");
    if (data.mode !== "accounts") return capabilityReply("mode");
    if (!["registration","recovery","avatars"].every(k=>typeof data[k] === "boolean")) return capabilityReply("flags");
    stage = "response";
    return capabilityReply("ok", {
      mode: "accounts", registration: data.registration, recovery: data.recovery,
      avatars: data.avatars, management: false, rules: false
    });
  } catch (error) {
    return capabilityReply(error?.name === "AbortError" || error?.name === "TimeoutError" ? "timeout" : stage);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
  }
}
