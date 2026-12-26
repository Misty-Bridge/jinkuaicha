// Only launched by test-capacity.sh in a disposable network & mount namespace.
import {createRequire} from "node:module";
type Session="a"|"b"|"fresh"|"last";
type User={id:string,email:string,password:string,newpw:string} & Partial<Record<Session,string>>;
type Reply={status:number,token?:string};
interface FixtureClient {
  connect():Promise<void>;
  end():Promise<void>;
  query(text:string,parameters?:unknown[]):Promise<{rows:{count:string}[]}>;
}
const pg=createRequire(import.meta.url)("pg") as {Client:new(options:Record<string,string|number>)=>FixtureClient};
import {randomBytes,randomUUID} from "node:crypto";
import {execFileSync} from "node:child_process";
import {readFileSync} from "node:fs";
import {setTimeout as sleep} from "node:timers/promises";
const [n,dir,cost]=process.argv.slice(2);
const read=(f:string)=>readFileSync(dir+"/"+f,"utf8").trim();
function assert(v:unknown):asserts v {if(!v)throw Error("check");}
assert(process.cwd()==="/run/fixture" && process.versions.node.startsWith("24.") &&
  ["1","2","4"].includes(n) && ["10","12"].includes(cost) &&
  /^\/sys\/fs\/cgroup\/jkc03\.[a-zA-Z0-9]{6}$/.test(dir));
let phase="limits";
const db=new pg.Client({host:"/run/jkc-identity",port:55439,database:"jkc_identity",user:"fixture_owner",statement_timeout:3000});
function limits(){
  assert(+read("memory.swap.max")===0 && +read("memory.swap.current")===0);
  assert(+read("memory.high")===144*1048576 && +read("memory.max")===176*1048576 && read("cpu.max")==="25000 100000");
  assert(!/^(max|oom|oom_kill|high) [1-9]/m.test(read("memory.events")));
}
const root="http://127.0.0.1:18194/api/v1/";
async function api(path:string,body?:object|null,token?:string|null,signal=AbortSignal.timeout(6000)){
  const headers:Record<string,string>={"content-type":"application/json"};
  if(token)headers.authorization="Bearer "+token;
  const res=await fetch(root+path,{method:body?"POST":"GET",body:body?JSON.stringify(body):undefined,headers,signal});
  const data=(await res.json() as {data?:{token?:string}}).data;
  return {status:res.status,token:data?.token};
}
async function count(table:string){
  return +(await db.query("SELECT count(*) FROM jkc_identity."+table)).rows[0].count;
}
const users:User[]=Array.from({length:+n},()=>({id:randomUUID(),email:randomUUID()+"@example.invalid",password:randomUUID(),newpw:randomUUID()}));
const login=(u:User,pw=u.password,signal?:AbortSignal)=>api("auth/login",{email:u.email,password:pw},null,signal);
async function wave(label:string,call:(u:User)=>Promise<Reply>,expected:number,save?:Session){
  phase=label;limits();
  const start=performance.now();
  const result=await Promise.all(users.map(async u=>{
    const r=await call(u);
    if(save && r.status===200){assert(r.token);u[save]=r.token;}
    return [r.status,Math.round(performance.now()-start)];
  }));
  console.log(label+" status_ms="+result.map(x=>x.join("/")).join(",")+" peak_kib="+Math.ceil(+read("memory.peak")/1024));
  limits();
  assert(result.every(x=>x[0]===expected));
}
async function exercise(){
  console.log(["memory.high","memory.max","memory.swap.max","cpu.max"].map(read).join(","));limits();
  phase="startup";
  await db.connect();
  assert(await count("accounts")===0);
  for(let i=0;i<60;i++){
    try{if((await fetch("http://127.0.0.1:18194/healthz",{signal:AbortSignal.timeout(500)})).ok)break;}catch{}
    await sleep(50);
  }
  phase="seed";
  for(const u of users){
    const salt="$2b$"+cost+"$"+randomBytes(16).toString("base64").replaceAll("+",".").slice(0,21)+".";
    const hash=execFileSync("/usr/bin/perl",["-e","print crypt(scalar <STDIN>,$ARGV[0])",salt],
      {input:u.password,encoding:"utf8",stdio:["pipe","pipe","ignore"]});
    assert(hash.length===60);
    await db.query("INSERT INTO jkc_identity.accounts(id,email,password_hash,state) VALUES($1,$2,$3,'active')",[u.id,u.email,hash]);
  }
  await wave("anonymous",()=>api("auth/me"),401);
  await wave("isolated",()=>api("admin/users"),404);
  phase="upgrade";
  const t0=performance.now();
  const first=await Promise.all(users.map(async u=>{
    const r=await login(u);
    if(r.status===200){assert(r.token);u.a=r.token;}
    return [r.status,Math.round(performance.now()-t0)];
  }));
  console.log("upgrade status_ms="+first.map(x=>x.join("/")).join(","));
  limits();
  const deferred=users.filter(u=>!u.a);
  assert(first.every(x=>x[0]===200 || x[0]===429));
  assert(deferred.length===(+cost===12 && +n===4?2:0));
  assert(await count("sessions")===+n-deferred.length);
  assert(await count("accounts WHERE password_hash LIKE '$argon2id$%'")===+n-deferred.length);
  if(deferred.length){
    phase="separate synthetic requests";
    const t1=performance.now();
    await Promise.all(deferred.map(async u=>{
      const r=await login(u);assert(r.status===200 && r.token);u.a=r.token;
    }));
    console.log("next_wave_ms="+Math.round(performance.now()-t1));
    limits();
  }
  assert(await count("accounts WHERE password_hash LIKE '$argon2id$%'")===+n);
  await wave("relogin",u=>login(u),200,"b");
  assert(await count("sessions")===2*Number(n));
  await wave("change",u=>api("auth/password",{current_password:u.password,password:u.newpw},u.a),200);
  await wave("old_a",u=>api("auth/me",null,u.a),401);
  await wave("old_b",u=>api("auth/me",null,u.b),401);
  await wave("old_password",u=>login(u),401);
  await wave("new_password",u=>login(u,u.newpw),200,"fresh");
  phase="queued cancellation";
  await db.query("BEGIN");
  await db.query("LOCK TABLE jkc_identity.accounts IN ACCESS EXCLUSIVE MODE");
  const settled=await Promise.allSettled(users.map(u=>login(u,u.newpw,AbortSignal.timeout(100))));
  await db.query("ROLLBACK");
  assert(settled.every(r=>r.status==="rejected" && r.reason.name==="TimeoutError"));
  await sleep(250);
  assert(await count("sessions")===+n);
  phase="compute cancellation";
  const interrupted=await Promise.allSettled(users.map(u=>login(u,u.newpw,AbortSignal.timeout(25))));
  assert(interrupted.every(r=>r.status==="rejected" && r.reason.name==="TimeoutError"));
  if(+n===4){
    const probe=await login(users[0],users[0].newpw);
    console.log("overlap_status="+probe.status);
    assert(probe.status===429);
  }
  await sleep(1800);
  limits();
  console.log("cancelled_each="+n+" after_cancel_kib="+Math.ceil(+read("memory.current")/1024));
  assert(await count("sessions")===+n);
  await wave("logout",u=>api("auth/logout",{},u.fresh),200);
  await wave("logged_out",u=>api("auth/me",null,u.fresh),401);
  await wave("final_login",u=>login(u,u.newpw),200,"last");
  await wave("closure",u=>api("auth/close",{current_password:u.newpw,confirm:true},u.last),200);
  await wave("closed",u=>api("auth/me",null,u.last),401);
  assert(await count("sessions")===0 && await count("account_closures")===+n);
}
try{
  await exercise();
  phase="clean";
  await db.query("BEGIN");
  for(const u of users){
    await db.query("DELETE FROM jkc_identity.audit WHERE target_id=$1",[u.id]);
    await db.query("DELETE FROM jkc_identity.account_closures WHERE account_id=$1",[u.id]);
    await db.query("DELETE FROM jkc_identity.accounts WHERE id=$1 AND email=$2",[u.id,u.email]);
  }
  await db.query("COMMIT");
  assert(await count("accounts")===0 && await count("sessions")===0);
  await sleep(500);
  limits();
  console.log("cleanup_ok=1");
}catch(err){
  const e=err instanceof Error?err:new Error();
  console.log("line="+(e.stack?.match(/capacity.mts:\d+/g)??[])); console.log("stopped="+phase+" reason="+(e.name==="TimeoutError"?"timeout":"assertion"));
  process.exitCode=1;
}finally{await db.end().catch(()=>{});}
