import test from "node:test";
import assert from "node:assert/strict";
import { randomBytes, randomUUID } from "node:crypto";
import {handle,sdkClients} from "./adapters.ts";

test("DirectMail model, scoped destinations, default off",async()=>{
  let sent=0;
  const opts={mail:{sender:"sender@example.invalid",client:{async singleSendMail(request:any){
    assert.ok(request.toAddress==="target@example.invalid" && request.addressType===1 && !request.replyToAddress);
    assert.ok(request.textBody.includes("15") && !request.htmlBody && !request.bccAddress);
    sent++;
    return {statusCode:200};
  }}}};
  const message=(kind:string,to="target@example.invalid")=>Buffer.from(JSON.stringify({to,kind,token:randomBytes(32).toString("hex")}));
  await assert.rejects(handle(await sdkClients(),"POST","/mail",message("verify")));
  for(const kind of ["verify","reset"])await handle(opts,"POST","/mail",message(kind));
  await assert.rejects(handle(opts,"POST","/mail",message("other")));
  await assert.rejects(handle(opts,"POST","/mail",message("reset","a@example.invalid,b@example.invalid")));
  assert.equal(sent,2);
});
test("private object naming and scoped read", async()=>{
  const map=new Map<string,Buffer>();
  const storage={
   async put(key:string,data:Buffer,opts:any){
    assert.equal(opts.headers["x-oss-object-acl"],"private");
    assert.equal(opts.headers["x-oss-forbid-overwrite"],"true");
    map.set(key,data);return {res:{status:200}};
   },
   async get(key:string){const content=map.get(key); if(!content)throw Error();return {content,res:{status:206}};}
  };
  const owner=randomUUID(),path="/avatar/"+owner+"/"+randomUUID();
  const bytes=Buffer.from([137,80,78,71,13,10,26,10]);
  await handle({storage},"PUT",path,bytes);
  assert.deepEqual(await handle({storage},"GET",path,Buffer.alloc(0)),bytes);
  await assert.rejects(handle({storage},"GET",path.replace(owner,randomUUID()),Buffer.alloc(0)));
  await assert.rejects(handle({storage},"PUT",path+"/../",bytes));
});
test("official clients accept injected temporary providers without outbound I/O",async()=>{
  const ephemeral=()=>randomBytes(16).toString("hex");
  const provider={async getCredential(){return {accessKeyId:ephemeral(),accessKeySecret:ephemeral(),securityToken:ephemeral()};}};
  const clients=await sdkClients({
    mail:{sender:"sender@example.invalid",regionId:"cn-hangzhou",provider},
    storage:{region:"oss-cn-beijing",bucket:"synthetic-bucket",provider}
  });
  assert.equal(typeof clients.mail?.client.singleSendMail,"function");
  assert.equal(typeof clients.storage?.put,"function");
  assert.equal(typeof clients.storage?.get,"function");
  await assert.rejects(sdkClients({storage:{region:"oss-cn-beijing",bucket:"synthetic-bucket",provider:{
    async getCredential(){return {accessKeyId:"",accessKeySecret:"",securityToken:""};}
  }}}));
});
test("official SDK request construction stops at transport",async()=>{
  const provider={async getCredential(){
    return {accessKeyId:randomUUID(),accessKeySecret:randomUUID(),securityToken:randomUUID()};
  }};
  const clients=await sdkClients({
    mail:{sender:"sender@example.invalid",regionId:"cn-hangzhou",provider},
    storage:{region:"oss-cn-beijing",bucket:"synthetic-bucket",provider}
  });
  const mail=clients.mail!.client as any;
  const storage=clients.storage as any;
  let calls=0;
  mail.callApi=async(params:any,req:any)=>{
    assert.ok(params.action==="SingleSendMail" && params.method==="POST" && params.protocol==="HTTPS");
    assert.ok(req.body.ToAddress==="target@example.invalid" && req.body.AddressType===1);
    assert.ok(req.body.TextBody && !req.body.BccAddress);
    calls++;
    return {statusCode:200,body:{}};
  };
  const png=Buffer.from([137,80,78,71,13,10,26,10]);
  storage.request=async(params:any)=>{
    assert.ok(params.object.startsWith("avatars/"));
    if(params.method==="PUT")assert.ok(params.headers["x-oss-object-acl"]==="private");
    else assert.ok(params.method==="GET" && params.headers.Range==="bytes=0-2097152");
    calls++;
    return {res:{status:200},data:png};
  };
  for(const kind of ["verify","reset"]){
    const message=Buffer.from(JSON.stringify({to:"target@example.invalid",token:randomBytes(32).toString("hex"),kind}));
    await handle(clients,"POST","/mail",message);
  }
  const path="/avatar/"+randomUUID()+"/"+randomUUID();
  await handle(clients,"PUT",path,png);
  await handle(clients,"GET",path,Buffer.alloc(0));
  assert.equal(calls,4);
});

import {service,temporaryProvider} from "./start.ts";

test("foreground adapter rejects missing/ambiguous activation and stale service grants",async()=>{
  assert.throws(()=>service([]));
  assert.throws(()=>service(["--enable","mail"]));
  assert.throws(()=>service(["--enable","mail"],"avatars"));
  assert.equal(service(["--enable","mail"],"mail"),"mail");
  let now=Date.now();
  const grant={service:"mail",expiresAt:new Date(now+120000).toISOString(),
      accessKeyId:randomUUID(),accessKeySecret:randomUUID(),securityToken:randomUUID()};
  assert.throws(()=>temporaryProvider(grant,"avatars"));
  for(const delta of [-1,60000,3600001]){
    assert.throws(()=>temporaryProvider({...grant,expiresAt:new Date(now+delta).toISOString()},"mail",()=>now));
  }
  const provider=temporaryProvider(grant,"mail",()=>now);
  assert.ok(provider.valid());
  now+=60001;
  assert.ok(!provider.valid());
  await assert.rejects(provider.getCredential());
});
