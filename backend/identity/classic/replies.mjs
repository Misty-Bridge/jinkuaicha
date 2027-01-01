// Only publish the expected successful payload. Never proxy upstream messages, raw headers or errors.
function safeValue(value) {
  if (value === null || typeof value === "boolean" || typeof value === "number") return value;
  if (typeof value !== "string" || /(?:^|[^a-f0-9])[a-f0-9]{64}(?:$|[^a-f0-9])/i.test(value))
    throw new Error("invalid field");
  return value;
}
function fields(src, names) {
  if (!src || typeof src !== "object" || Array.isArray(src)) throw new Error("invalid record");
  const answer = {};
  for (const key of names) if (Object.hasOwn(src,key)) answer[key]=safeValue(src[key]);
  return answer;
}
function profile(src) {
  return fields(src,["id","email","nickname","role","created_at","last_sign_in_at","has_avatar"]);
}
function publicPayload(path,method,src) {
  if (path==="auth/me") return profile(src);
  if (path==="admin/users" && method==="GET" && Array.isArray(src))
    return src.map(item=>fields(item,["id","nickname","role","state","created_at","last_login"]));
  if (path==="settings") {
    const prefs=fields(src,["dark_mode","default_page","page_size","show_suspended"]);
    prefs.columns_config=JSON.parse(JSON.stringify(src.columns_config??null,(k,v)=>{
      if (/token|password|secret|credential|authorization|cookie|__proto__|^error$|^message$/i.test(k))
        throw new Error("invalid settings key");
      return typeof v==="object" ? v : safeValue(v);
    }));
    return prefs;
  }
  if (path==="watchlist" && method==="GET" && Array.isArray(src))
    return src.map(item=>fields(item,["fund_code"]));
  if (path==="watchlist" || path.startsWith("watchlist/")) return fields(src,["fund_code","added","deleted"]);
  const permitted = {
    "auth/logout":["logged_out"],"auth/password":["changed"],"auth/close":["closed","cleanup_pending"],
    "auth/avatar":["has_avatar"],"auth/register":["accepted","verification_required"],
    "auth/recover":["accepted"],"auth/verify":["verified"],"auth/reset":["reset"]
  };
  if (!Object.hasOwn(permitted,path)) throw new Error("unexpected response");
  return fields(src,permitted[path]);
}
