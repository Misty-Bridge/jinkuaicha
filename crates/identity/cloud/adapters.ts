// No automatic startup, credential discovery or outbound calls on import.
import { createRequire } from "node:module";
import { createServer, type IncomingMessage } from "node:http";
import { chmodSync, lstatSync } from "node:fs";
const load = createRequire(import.meta.url);
const dm = load("@alicloud/dm20151123");
const OSS = load("ali-oss");

type Options = {
  mail?: { sender: string, client: { singleSendMail(request: unknown): Promise<{statusCode:number}> } },
  storage?: {
    put(key:string, bytes:Buffer, options:object):Promise<{res:{status:number}}>,
    get(key:string, path:null, options:object):Promise<{content:Buffer,res:{status:number}}>
  }
};

// Scoped STS providers are supplied independently by the deployment host.
// No default provider chain, long-lived fallback, environment or file loads.
type Temporary = {accessKeyId:string,accessKeySecret:string,securityToken:string};
type Provider = {getCredential():Promise<Temporary>};
type Scoped = {
  mail?:{sender:string,regionId:string,provider:Provider},
  storage?:{region:string,bucket:string,provider:Provider}
};
async function temporary(provider:Provider) {
  const value=await provider.getCredential();
  if(!value?.accessKeyId || !value.accessKeySecret || !value.securityToken) throw Error("temporary identity required");
  return value;
}
export async function sdkClients(options:Scoped={}):Promise<Options> {
  const clients:Options={};
  const {mail,storage}=options;
  if(mail){
    if(!address.test(mail.sender)||!/^cn-[a-z0-9-]+$/.test(mail.regionId)) throw Error("invalid sender configuration");
    const credential={getCredential:()=>temporary(mail.provider)};
    clients.mail={sender:mail.sender,client:new dm.default({
      credential,regionId:mail.regionId,protocol:"https",connectTimeout:3000,readTimeout:8000
    })};
  }
  if(storage){
    if(!/^oss-cn-[a-z0-9-]+$/.test(storage.region)||!/^[a-z0-9][a-z0-9-]{1,61}[a-z0-9]$/.test(storage.bucket)) throw Error("invalid private bucket");
    const refreshSTSToken=async()=>{
      const {accessKeyId,accessKeySecret,securityToken}=await temporary(storage.provider);
      return {accessKeyId,accessKeySecret,stsToken:securityToken};
    };
    clients.storage=new OSS({region:storage.region,bucket:storage.bucket,...await refreshSTSToken(),
      refreshSTSToken,refreshSTSTokenInterval:60000,authorizationV4:true,secure:true,timeout:10000,retryMax:0});
  }
  return clients;
}

const uuid = "[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}";
const avatar = new RegExp("^/avatar/("+uuid+")/("+uuid+")$");
const png = Buffer.from([137,80,78,71,13,10,26,10]);
const address = /^[a-zA-Z0-9._+%-]+@[a-zA-Z0-9.-]+$/;
const max = 2*1024*1024;
export async function handle(opts:Options, method:string, path:string, data:Buffer) {
  if(method==="POST" && path==="/mail" && opts.mail) {
    if(data.length>1024) throw Error();
    const msg=JSON.parse(data.toString("utf8"));
    if(!msg || typeof msg.to!=="string" || !address.test(msg.to) || msg.to.length>254 ||
       !address.test(opts.mail.sender) || typeof msg.token!=="string" || !/^[a-f0-9]{64}$/.test(msg.token) ||
       !["verify","reset"].includes(msg.kind) || Object.keys(msg).length!==3) throw Error();
    const purpose=msg.kind==="verify"?"验证邮箱":"重置密码";
    const result=await opts.mail.client.singleSendMail(new dm.SingleSendMailRequest({
      accountName:opts.mail.sender,addressType:1,replyToAddress:false,toAddress:msg.to,
      subject:"金快查 · "+purpose,
      textBody:"请在金快查的"+purpose+"页面输入以下一次性验证码。15 分钟内有效。\n"+msg.token+"\n如非本人操作，请忽略本邮件。"
    }));
    if(result.statusCode!==200) throw Error();
    return Buffer.alloc(0);
  }
  const match=avatar.exec(path);
  if(!match || !opts.storage) throw Error();
  const key="avatars/"+match[1]+"/"+match[2]+".png";
  if(method==="PUT" && data.length<=max && data.subarray(0,8).equals(png)) {
    const result=await opts.storage.put(key,data,{mime:"image/png",headers:{
      "x-oss-object-acl":"private","x-oss-forbid-overwrite":"true","Cache-Control":"no-store"
    }});
    if(result.res.status!==200) throw Error();
    return Buffer.alloc(0);
  }
  if(method==="GET" && !data.length) {
    const result=await opts.storage.get(key,null,{headers:{Range:"bytes=0-"+max}});
    if(![200,206].includes(result.res.status) || result.content.length>max ||
        !result.content.subarray(0,8).equals(png)) throw Error();
    return result.content;
  }
  throw Error();
}

async function body(request:IncomingMessage) {
  const chunks:Buffer[]=[];
  let size=0;
  for await (const chunk of request) {
    size+=chunk.length;
    if(size>max) throw Error();
    chunks.push(chunk);
  }
  return Buffer.concat(chunks);
}

// Only a protected Unix socket. A private parent directory and restrictive umask
// must be provisioned by the host. Do not expose this protocol via reverse proxy.
export function requestHandler(opts:Options,valid:()=>boolean=()=>true) {
  return async(req:IncomingMessage,res:import("node:http").ServerResponse)=>{
    try {
      if(!valid())throw Error();
      if(req.method==="HEAD" && ((opts.mail && req.url==="/ready/mail") || (opts.storage && req.url==="/ready/avatars"))){res.writeHead(204,{"cache-control":"no-store"}).end();return;}
      const result=await handle(opts,req.method??"",req.url??"",await body(req));
      res.writeHead(result.length?200:204,{"cache-control":"no-store","content-type":"application/octet-stream"}).end(result);
    } catch {res.writeHead(503).end();}
  };
}
export function listen(opts:Options,valid:()=>boolean) {
  if(process.platform!=="linux" || (Boolean(opts.mail)===Boolean(opts.storage)) || !valid()) throw Error("disabled");
  const root=opts.mail?"/run/jkc-mail":"/run/jkc-private";
  const path=root+"/adapter.sock";
  const dir=lstatSync(root);
  if(!dir.isDirectory() || (dir.mode & 0o027)!==0 ||
     (dir.uid!==0 && dir.uid!==process.getuid?.()) || (process.umask() & 0o007)!==0o007)
    throw Error("restricted directory and umask required");
  const server=createServer({requestTimeout:15000,headersTimeout:5000},requestHandler(opts,valid));
  return server.listen(path,()=>chmodSync(path,0o660));
}
