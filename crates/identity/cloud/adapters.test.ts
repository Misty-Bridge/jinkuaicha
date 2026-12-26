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
