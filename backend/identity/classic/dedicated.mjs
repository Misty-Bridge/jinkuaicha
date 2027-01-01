import { readFileSync } from 'node:fs';
import assert from 'node:assert/strict';
const replies = readFileSync(new URL('./replies.mjs',import.meta.url),'utf8').replaceAll('\r\n','\n');
const success = String.raw`    const invalid = () => logout ? expire(failure(502)) : failure(502);
    const {status}=response;
    if (!response.ok) {
      const safe=[400,401,403,404,409,413,415,429,503].includes(status) ? status : 502;
      const rejected=failure(safe);
      return logout ? expire(rejected) : rejected;
    }
    const type=response.headers.get("content-type")?.split(";")[0]?.trim().toLowerCase();
    if (avatar && method==="GET" && type==="image/png")
      return new Response(response.body,{status,headers:{...headers,"Content-Type":"image/png"}});
    if (type!=="application/json") return invalid();
    const json=await response.json();
    if (!json || json.code!==0 || !json.data || typeof json.data!=="object") return invalid();
    const data=json.data;
    if (pathname==="/api/v1/auth/login" && method==="POST") {
      if (typeof data.token!=="string" || !/^[0-9a-f]{64}$/.test(data.token) ||
          typeof data.expires_at!=="string" || !data.user) return invalid();
      const end=Math.min(Date.parse(data.expires_at),Date.now()+86400000);
      const seconds=Math.floor((end-Date.now())/1000);
      if (!Number.isFinite(seconds)||seconds<1) return invalid();
      const id=crypto.randomUUID();
      const reply=Response.json({code:0,data:{
        user:profile(data.user),expires_at:new Date(end).toISOString(),session_id:id
      }},{status,headers});
      reply.headers.set("Set-Cookie",cookieName+"="+data.token+"."+end+"."+id+"; Max-Age="+seconds+attributes);
      return reply;
    }
    if (Object.hasOwn(data,"token"))return invalid();
    const safe=publicPayload(pathname.slice(8),method,data);
    if (cookie && me) {
      safe.session_id=cookie.id;
      safe.expires_at=new Date(cookie.end).toISOString();
    }
    const reply=Response.json({code:0,data:safe},{status,headers});
    if (logout || method==="POST" && /^\/api\/v1\/auth\/(password|close|reset)$/.test(pathname))
      return expire(reply);
    return reply;

`;
export function dedicatedAccountProxy(source) {
  const replace = (before, after) => {
    assert.equal(source.split(before).length, 2);
    source=source.replace(before,()=>after);
  };
  const block = (first,last,text) => {
    const i=source.indexOf(first),j=source.indexOf(last,i);
    assert(i>=0 && j>i);
    source=source.slice(0,i)+text+source.slice(j);
  };
  replace('const site = { JKC_API_ORIGIN: "https://account-origin.jinkuaicha.com" };',
    'const dedicatedOrigin = "https://account-origin.jinkuaicha.com";\nconst site = Object.freeze({ JKC_API_ORIGIN: dedicatedOrigin });');
  replace('if (origin !== "https://api.jinkuaicha.com") return failure(503);',
    'if (origin !== dedicatedOrigin) return failure(503);');
  block('  if (pathname === "/api/v1/auth/capabilities") {','  const monitor =','');
  replace('for (const key of ["Authorization", "Content-Type", "Accept"])','for (const key of ["Content-Type", "Accept"])');
  block('    const invalid = () => logout','  } catch {\n    return logout ?',success+'\n');
  replace('async function onRequest({ request, env }) {',replies+'\nasync function onRequest({ request, env }) {');
  return source;
}
