// Capability state belongs to the Beijing source, not to a release-time constant.
const enabled:Record<string,string[]> = /*ALLOWED*/;
const site = {JKC_API_ORIGIN:"https://api.jinkuaicha.com"};
const userId=/^[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}$/;
const publicAccount=new Set(["auth/login","auth/register","auth/recover","auth/verify","auth/reset"]);
async function liveCapabilities() {
  try {
    const r=await fetch(site.JKC_API_ORIGIN+"/api/v1/auth/capabilities",{
      method:"GET",redirect:"manual",cache:"no-store",headers:{Accept:"application/json"},
      signal:AbortSignal.timeout(8000)
    });
    if(r.status!==200 || r.headers.get("content-type")?.split(";")[0]?.trim().toLowerCase()!=="application/json")return failure(502);
    const {code,data}=await r.json() as any;
    if(code!==0 || data?.mode!=="accounts" || !["registration","recovery","avatars"].every(k=>typeof data[k]==="boolean"))return failure(502);
    return Response.json({code:0,data:{mode:"accounts",registration:data.registration,recovery:data.recovery,
      avatars:data.avatars,management:false,rules:false}},{headers});
  }catch{return failure(502);}
}
export default {
  async fetch(request: Request, env: {ASSETS?: {fetch(r:Request):Promise<Response>}}) {
    const url=new URL(request.url);
    if (!url.pathname.startsWith("/api/")) return env.ASSETS ? env.ASSETS.fetch(request) : failure(404);
    if (!url.pathname.startsWith("/api/v1/")) return failure(404);
    if (!["https://www.jinkuaicha.com","https://jinkuaicha.com"].includes(url.origin)) return failure(403);
    const key=url.pathname.slice(8);
    const watch=/^watchlist\/[0-9]{6}$/.test(key);
    const admin=key.startsWith("admin/users/") && userId.test(key.slice(12));
    const allowed=watch ? ["DELETE"] : admin ? ["POST"] : Object.hasOwn(enabled,key) && enabled[key];
    if (!allowed) return failure(404);
    if (!allowed.includes(request.method)) return failure(405);
    if (url.search && !(key==="admin/users" && url.search.startsWith("?after=") && userId.test(url.search.slice(7)))) return failure(400);
    if (request.headers.has("authorization") || admin) return failure(403);
    if (key==="auth/capabilities") return liveCapabilities();
    if (!publicAccount.has(key) && !readSession(request)) return failure(401);
    return onRequest({request,env:site});
  }
};
