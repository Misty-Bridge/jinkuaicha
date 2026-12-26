// Node 24. Run on a disposable, loopback-only test host with a trusted Nginx binary.
import assert from "node:assert/strict";
import { spawn, spawnSync } from "node:child_process";
import { mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createServer, request, type Server } from "node:http";
import { tmpdir } from "node:os";
import { isAbsolute, join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";

const bin = process.argv[2];
assert(bin && isAbsolute(bin) && process.argv.length === 3, "Expected an absolute Nginx path");
const host = "127.0.0.1";
const win = process.platform === "win32";
const dir = mkdtempSync(join(tmpdir(), "jkc-origin-"));
const prefix = dir.replaceAll("\\", "/") + "/";
const args = ["-p", prefix, "-c", "nginx.conf"];
const options = { cwd: dir, windowsHide: true, timeout: 5000, env: {
  PATH: process.env.PATH, SystemRoot: process.env.SystemRoot, TEMP: dir, TMP: dir
} };
const servers: Server[] = [];
const hits: string[] = [];
let active = false;
let tests = 0;
let stage = "setup";
const marker = "Bearer synthetic-session";
function mock(service: "accounts" | "modules" | "market") {
  return createServer(async (req, res) => {
    const path = req.url!;
    hits.push(service);
    const chunks = [];
    for await (const chunk of req) chunks.push(chunk);
    const body = Buffer.concat(chunks).toString();
    const h = req.headers;
    const hasAuth = service !== "market" && !path.endsWith("/login");
    const clean = !h.cookie && !h["x-forwarded-for"] && !h["x-user-id"] &&
      !h["x-real-ip"] && !h["x-forwarded-host"] && h.host === "next.invalid" &&
      h.authorization === (hasAuth ? marker : undefined) && h.accept === "application/json";
    if (!clean) { res.writeHead(500); res.end(); return; }
    res.setHeader("Content-Type", "application/json");
    res.setHeader("Set-Cookie", "fixture=discard");
    res.setHeader("Authorization", marker);
    res.setHeader("Access-Control-Allow-Origin","*");
    res.setHeader("Access-Control-Allow-Credentials","true");
    res.setHeader("Cache-Control", "public");
    if (path.endsWith("/login")) active = true;
    if (path.endsWith("/logout")) {
      active = false;
      res.writeHead(body ? 400 : 204); res.end(); return;
    }
    if (path.endsWith("/auth/me") && !active) res.statusCode = 401;
    if (path.endsWith("/assets/redirect")) {
      res.writeHead(302, {Location: "/"}); res.end(); return;
    }
    if (path.endsWith("/assets/offline")) {
      res.writeHead(503); res.end("<html>fixture</html>"); return;
    }
    if (path.endsWith("/assets/empty")) { res.writeHead(204); res.end(); return; }
    if (path.endsWith("/assets/slow")) { await sleep(9000); }
    res.end(JSON.stringify({service, path, method:req.method, body, type:h["content-type"]}));
  });
}
async function bind(s: Server, port: number) {
  await new Promise<void>((ok, fail) => {
    s.once("error", fail);
    s.listen(port, host, () => { servers.push(s); ok(); });
  });
}
async function stop(s: Server) {
  if (s.listening) await new Promise<void>(ok => s.close(() => ok()));
}
async function check(method:string, route:string, status:number, target = "", body = "",
                     type = "application/json", domain = "next.invalid") {
  const path = route.startsWith("/") ? route : "/api/v1/" + route;
  stage = method + " " + path;
  const before = hits.length;
  const reply = await new Promise<{status:number, raw:string, headers:import("node:http").IncomingHttpHeaders}>((ok,fail) => {
    const req = request({host, port:18090, method, path, agent:false, headers:{
      Host: domain, Authorization: marker, Cookie: "fixture=synthetic", "X-User-Id":"fixture",
      "X-Real-IP":"fixture", "X-Forwarded-For":"fixture", "X-Forwarded-Host":"wrong.invalid",
      Accept:"application/json", "Content-Type":type, "Content-Length":Buffer.byteLength(body)
    }}, res => {
      let raw = "";
      res.setEncoding("utf8").on("data", chunk => {raw += chunk;});
      res.on("end", () => ok({status:res.statusCode!, raw, headers:res.headers}));
    });
    req.setTimeout(12000, () => req.destroy(new Error("timeout")));
    req.on("error", fail);
    req.end(body);
  });
  assert.equal(reply.status,status);
  assert.equal(reply.headers["cache-control"],"no-store");
  assert.equal(reply.headers["set-cookie"],undefined);
  assert.equal(reply.headers.authorization,undefined);
  assert.equal(reply.headers["access-control-allow-origin"],undefined);
  assert.equal(reply.headers["access-control-allow-credentials"],undefined);
  assert.equal(reply.headers.location,undefined);
  assert.deepEqual(hits.slice(before),target ? [target] : []);
  if (status === 204) assert.equal(reply.raw,"");
  else {
    assert.match(reply.headers["content-type"] || "", /^application\/json/);
    const parsed = JSON.parse(reply.raw);
    if (!target || status === 503) assert.equal(parsed.code,status);
    else assert.deepEqual(parsed,{service:target,path,method,body,type});
  }
  tests++;
}

let proc: ReturnType<typeof spawn> | undefined;
try {
  mkdirSync(join(dir,"logs"));
  const config = readFileSync(new URL("./next-origin.conf", import.meta.url),"utf8");
  writeFileSync(join(dir,"nginx.conf"),win ? config.replace("/dev/null emerg","logs/error.log emerg") : config);
  const accounts = mock("accounts");
  const market = mock("market");
  await bind(accounts,18086);
  await bind(market,18088);
  const modules = mock("modules");
  await bind(modules,18087);
  const guard = createServer();
  await bind(guard,18090);
  await stop(guard);
  const syntax = spawnSync(bin,[...args,"-t"],options);
  if (syntax.status !== 0) {
    const reason = String(syntax.stderr).replaceAll(dir,"TEST").replaceAll(prefix,"TEST/");
    throw new Error("Nginx -t failed: " + (syntax.error?.name ?? reason.slice(0,350)));
  }
  proc = spawn(bin,[...args,"-g","daemon off;"],{...options,timeout:0,stdio:"ignore"});
  for(let i=0;i<60;i++) {
    await sleep(100);
    assert.equal(proc.exitCode,null,"Nginx stopped");
    try {await check("GET","health",200,"market"); break;}
    catch (err) {if ((err as NodeJS.ErrnoException).code !== "ECONNREFUSED") throw err;}
  }
  assert(tests>0);
  await check("POST","auth/login",200,"accounts","{}");
  await check("GET","auth/me",200,"accounts");
  for(const method of ["PATCH","PUT"]) await check(method,"auth/me",200,"accounts","{}");
  for(const route of ["auth/password","auth/close"]) await check("POST",route,200,"accounts","{}");
  for(const route of ["alerts","formulas","formulas/groups"]) {
    await check("GET",route,200,"modules");
    await check("POST",route,200,"modules","{}");
  }
  await check("GET","formulas/1",200,"modules");
  for(const route of ["formulas/1?version=2","formulas/groups/2","alerts/1/toggle"])
    await check("PUT",route,200,"modules","{}");
  for(const route of ["formulas/1","formulas/groups/2","alerts/1"])
    await check("DELETE",route,200,"modules");
  await check("GET","watchlist",200,"accounts");
  await check("POST","watchlist",200,"accounts",'{"fund_code":"000001"}');
  await check("DELETE","watchlist/000001",200,"accounts");
  await check("GET","settings",200,"accounts");
  await check("PUT","settings",200,"accounts","{}","application/json; charset=utf-8");
  await check("POST","auth/logout",204,"accounts");
  await check("GET","auth/me",401,"accounts");
  for (const path of ["funds","funds?page=2","funds/000001/holdings","funds/rankings",
    "assets/demo/chart","data/batch","data/fund/000001"]) await check("GET",path,200,"market");
  await check("POST","funds/query",200,"market",'{"codes":["000001"]}');
  await check("GET","assets/empty",204,"market");
  await check("GET","assets/redirect",503,"market");
  await check("GET","assets/offline",503,"market");
  await check("GET","assets/slow",503,"market");
  await check("POST","auth/login",200,"accounts","{}");
  await check("GET","auth/me",200,"accounts");
  await check("POST","auth/logout",204,"accounts");
  for (const path of ["admin/users","admin/monitor","admin/diagnose/example","admin/audit-log","diagnostics",
    "auth/capabilities","auth/me?q=1","alerts/0","formulas/1?version=2&x=3","formulas//1",
    "formulas/%31","formulas/../alerts","alerts?x=1","stream","/readyz","/healthz",
    "accounts","auth/register","auth/avatar","watchlist/123","funds/query?codes=1"])
    await check("GET",path,404);
  await check("POST","auth/register",404,"","{}");
  await check("POST","funds/query?q=x",404,"","{}");
  for(const route of ["auth/register","auth/recover","auth/reset","auth/verify","admin/refresh"])
    await check("POST",route,404,"","{}");
  await check("PUT","auth/avatar",404,"","{}","image/png");
  await check("DELETE","auth/me",405);
  await check("PATCH","auth/me",415,"","{}","text/plain");
  await check("PUT","formulas/1",405,"","{}");
  await check("DELETE","formulas/1?version=2",405);
  await check("GET","alerts/1/toggle",405);
  await check("GET","auth/password",405);
  await check("GET","funds/query",405);
  await check("POST","funds/query",415,"","{}","text/plain");
  await check("POST","auth/login",415);
  await check("POST","funds/query",413,"","x".repeat(65537));
  await check("GET","health",404,"","","application/json","wrong.invalid");
  await stop(modules);
  await check("POST","alerts",503,"","{}");
  await check("GET","settings",200,"accounts");
  await check("GET","health",200,"market");
  await bind(modules,18087);
  await stop(accounts);
  await check("POST","auth/password",503,"","{}");
  await check("GET","alerts",200,"modules");
  await check("POST","auth/login",503,"","{}");
  await check("GET","funds",200,"market");
  await bind(accounts,18086);
  await stop(market);
  await check("GET","formulas",200,"modules");
  await check("POST","funds/query",503,"","{}");
  await check("GET","settings",200,"accounts");
  console.log("Synthetic Nginx assertions passed:",tests);
} catch (e) {
  console.error("Synthetic test failed:",stage, e instanceof Error ? e.message : "error");
  process.exitCode=1;
} finally {
  if(proc && proc.exitCode === null && proc.pid) {
    spawnSync(bin,[...args,"-s","quit"],options);
    for(let i=0; i<50 && proc.exitCode===null;i++) await sleep(100);
    if(proc.exitCode===null) {
      spawnSync(bin,[...args,"-s","stop"],options);
      for(let i=0; i<20 && proc.exitCode===null;i++) await sleep(100);
    }
  }
  for(const server of servers) await stop(server);
  if(proc && proc.exitCode===null && proc.pid) throw new Error("Test process still running");
  rmSync(dir,{recursive:true,force:true});
}
