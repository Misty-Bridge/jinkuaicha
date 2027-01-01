// Launch from any folder. Output contains only the static allowlist and two Pages control files.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {createRequire} from 'node:module';
import {readFileSync,writeFileSync,mkdirSync,existsSync} from 'node:fs';
import {resolve,dirname} from 'node:path';
import {fileURLToPath} from 'node:url';
const dir=dirname(fileURLToPath(import.meta.url)),base=resolve(dir,"../../..");
const {transform}=createRequire(resolve(base,'web/package.json'))('esbuild');
const hash=b=>createHash('sha256').update(b).digest('hex');
import {mkdtempSync,rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {execFileSync} from 'node:child_process';
const [source,output]=process.argv.slice(2);
assert(source && output && !existsSync(output),'Provide --gateway-only or a classic source directory and a fresh output directory');
const gatewayOnly=source==='--gateway-only';
const changed=['classic.html',...['account','admin','auth','favorites-sync','settings-sync','supabase'].map(n=>'js/'+n+'.js')];
const files=new Map();
if (!gatewayOnly) {
  const scratch=mkdtempSync(resolve(tmpdir(),'classic-'));
  try {
    execFileSync(process.env.PYTHON||'python',['-IB',resolve(dir,'patch.py'),resolve(source),resolve(scratch,'assets')]);
    for (const name of changed) files.set(name,readFileSync(resolve(scratch,'assets',name)));
  } finally { rmSync(scratch,{recursive:true,force:true}); }
}
import {feedback} from './adjust.mjs';
import {adminCopy} from './admin-copy.mjs';
if (!gatewayOnly) feedback(files,hash);
if (!gatewayOnly) adminCopy(files,hash);
for(const n of gatewayOnly?[]:changed.slice(1)){
  const html=files.get('classic.html').toString(),expected=n+'?v='+hash(files.get(n)).slice(0,16);
  assert(html.includes(expected),expected);
  assert(!/supabase\.(?:co|com)|\/(?:rest|storage|auth)\/v1\b/i.test(files.get(n).toString()));
}
const core=readFileSync(resolve(base,'web/functions/api/[[path]].ts'),'utf8').replaceAll('\r\n','\n');
assert.equal(hash(core),'9484c5388d21df27cc2db8cca81549db372acad67310b7a730f073625972cec9');
const exact={
  'auth/capabilities':['GET'],'auth/login':['POST'],'auth/logout':['POST'],'auth/me':['GET','PATCH'],
  'auth/password':['POST'],'auth/close':['POST'],'auth/avatar':['GET','PUT'],'auth/register':['POST'],
  'auth/recover':['POST'],'auth/verify':['POST'],'auth/reset':['POST'],'watchlist':['GET','POST'],
  'settings':['GET','PUT'],'admin/users':['GET']
};
const include=[...Object.keys(exact),'watchlist/*','admin/users/*'].map(n=>'/api/v1/'+n);
const wrapper=readFileSync(resolve(dir,'outer.ts'),'utf8').replaceAll('\r\n','\n').replace('/*ALLOWED*/',JSON.stringify(exact));
const {code}=await transform(core.replace('export async function onRequest','async function onRequest')+'\n'+wrapper,
  {loader:'ts',format:'esm',target:'es2022',legalComments:'none'});
assert(!code.includes('import ')&&code.includes('as default'));
// Older Pages compatibility dates throw on RequestInit.cache. Preserve
// no-store on the wire, and disable edge caching on both service fetches.
const sessionProxy=code
  .replaceAll('      cache: "no-store",','      cf: { cacheEverything: false, cacheTtl: -1 },')
  .replace('    const options = {\n      method,\n      headers: pass,',
    '    pass.set("Cache-Control", "no-store");\n    pass.set("Pragma", "no-cache");\n    const options = {\n      method,\n      headers: pass,');
// Keep the capability response classification independent of the application proxy.
import { dedicatedAccountProxy } from './dedicated.mjs';
const worker=dedicatedAccountProxy(sessionProxy);
const boundary='var stdin_default = {';
assert.equal(worker.split(boundary).length,2);
const capabilities=readFileSync(resolve(dir,'capabilities.mjs'),'utf8').replaceAll('\r\n','\n');
files.set('_worker.js',Buffer.from(worker.replace(boundary,()=>capabilities+'\n\n'+boundary)));
files.set('_routes.json',Buffer.from(JSON.stringify({version:1,include,exclude:[]},null,2)+'\n'));
const expected=JSON.parse(readFileSync(resolve(dir,'expected.json'),'utf8'));
assert.equal(files.size,gatewayOnly ? 2 : 9);
for (const [n,b] of files) assert.equal(hash(b),expected[n],n);
mkdirSync(output,{mode:0o700});
for (const [n,b] of files) {
  mkdirSync(dirname(resolve(output,n)),{recursive:true});
  writeFileSync(resolve(output,n),b,{flag:'wx'});
}
console.log('Verified overlay files:',files.size);
