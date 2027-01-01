// Run under Node 24. No platform bindings or external network.
import {readFileSync,mkdtempSync,rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {execFileSync} from 'node:child_process';
import {resolve} from 'node:path';
import assert from 'node:assert/strict';
import {randomBytes} from 'node:crypto';

const scratch=mkdtempSync(resolve(tmpdir(),'classic-edge-'));
const dest=resolve(scratch,'test');
const token=randomBytes(32).toString('hex');
const send=globalThis.fetch;
const origins=['https://www.jinkuaicha.com','https://jinkuaicha.com'];
let hits=0,broken=false;
globalThis.fetch=async (url,opts)=>{
  hits++;
  assert.equal(opts.redirect,'manual');
  assert(!Object.hasOwn(opts,'cache'));
  if(new URL(url).pathname!=="/api/v1/auth/capabilities") assert.deepEqual(opts.cf,{cacheEverything:false,cacheTtl:-1});
  assert.equal(new Headers(opts.headers).get('Cache-Control'),'no-store');
  assert.equal(new Headers(opts.headers).get('Pragma'),'no-cache');
  const u=new URL(url);
  assert.equal(u.origin,'https://account-origin.jinkuaicha.com');
  const headers=new Headers(opts.headers);
  assert(!headers.has('cookie'));
  if(broken)return new Response('html',{headers:{'content-type':'text/html'}});
  if(u.pathname==='/api/v1/auth/capabilities')
    return Response.json({code:0,data:{mode:'accounts',registration:true,recovery:false,avatars:true,management:true,rules:true}});
  if(u.pathname==='/api/v1/auth/login')
    return Response.json({code:0,data:{token,user:{id:crypto.randomUUID()},expires_at:new Date(Date.now()+60000).toISOString()}});
  assert.equal(headers.get('authorization'),'Bearer '+token);
  return Response.json({code:0,data:[]});
};
try {
  execFileSync(process.execPath,[resolve(import.meta.dirname,'build.mjs'),'--gateway-only',dest]);
  const source=readFileSync(resolve(dest,'_worker.js'));
  const {default:edge}=await import('data:text/javascript;base64,'+source.toString('base64'));
  const routes=JSON.parse(readFileSync(resolve(dest,'_routes.json')));
  assert.equal(new Set(routes.include).size,16);
  assert.deepEqual(routes.exclude,[]);
  for(const origin of origins) {
    const call=(path,method='GET',headers={})=>edge.fetch(new Request(origin+'/api/v1/'+path,{method,headers:{origin,...headers}}),{});
    const caps=await call('auth/capabilities');
    assert.deepEqual((await caps.json()).data,{mode:'accounts',registration:true,recovery:false,avatars:true,management:false,rules:false});
    const res=await call('auth/login','POST');
    assert.equal(res.status,200);
    assert(!(await res.clone().text()).includes(token));
    const sid=(await res.json()).data.session_id;
    const set=res.headers.get('set-cookie');
    assert.match(set,/; Path=\/; Secure; HttpOnly; SameSite=Strict/);
    const cookie=set.split(';')[0];
    const bound={cookie,'X-JKC-Session':sid};
    assert.equal((await call('watchlist','GET',bound)).status,200);
    const before=hits;
    assert.equal((await call('auth/me')).status,401);
    assert.equal((await call('auth/login','POST',{origin:'https://example.invalid'})).status,403);
    assert.equal((await call('admin/users/'+crypto.randomUUID(),'POST',bound)).status,403);
    assert.equal((await call('watchlist','GET',{cookie})).status,401);
    assert.equal((await call('watchlist','GET',{...bound,Authorization:'Bearer '+token})).status,403);
    assert.equal((await call('auth/avatar','DELETE',bound)).status,405);
    assert.equal((await call('settings?x=1','GET',bound)).status,400);
    assert.equal((await call('funds')).status,404);
    assert.equal(hits,before);
    broken=true;
    assert.equal((await call('auth/capabilities')).status,503);
    assert.equal((await call('auth/login','POST')).status,502);
    broken=false;
  }
  console.log('PASS dual site, 16 routes, cookie binding, denied calls, malformed upstream');
} finally {
  globalThis.fetch=send;
  rmSync(scratch,{recursive:true,force:true});
}
