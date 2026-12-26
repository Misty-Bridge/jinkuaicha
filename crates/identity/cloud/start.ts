// Foreground only. The host must supply a private, short-lived service credential.
import { constants, closeSync, fstatSync, lstatSync, openSync, readFileSync, realpathSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { listen, sdkClients } from "./adapters.ts";

type Service = "mail" | "avatars";
function refuse():never { throw Error("adapter unavailable"); }

export function service(args:string[],enabled?:string):Service {
  const [flag,kind]=args;
  if(args.length!==2 || flag!=="--enable" || kind!==enabled ||
     (kind!=="mail" && kind!=="avatars")) return refuse();
  return kind;
}

// Deployment-controlled metadata never shares a channel with HTTP input.
export function temporaryProvider(input:unknown,kind:Service,now:()=>number=Date.now){
  if(!input || typeof input!=="object") return refuse();
  const v=input as Record<string,unknown>;
  const fields=["service","expiresAt","accessKeyId","accessKeySecret","securityToken"];
  if(Object.keys(v).length!==fields.length || v.service!==kind ||
     !fields.every(k=>typeof v[k]==="string" && /^[!-~]+$/.test(v[k]))) return refuse();
  if(!/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d{1,3})?Z$/.test(String(v.expiresAt))) return refuse();
  const expiry=Date.parse(String(v.expiresAt));
  const valid=()=>Number.isFinite(expiry) && expiry>now()+60_000 && expiry<=now()+3_600_000;
  if(!valid()) return refuse();
  return {valid, async getCredential(){
    if(!valid()) return refuse();
    return {accessKeyId:String(v.accessKeyId),accessKeySecret:String(v.accessKeySecret),securityToken:String(v.securityToken)};
  }};
}

function readProtected(kind:Service){
  const directory=process.env.CREDENTIALS_DIRECTORY;
  const uid=process.getuid?.();
  if(!uid || !directory || !directory.startsWith("/run/credentials/") ||
      realpathSync(directory)!==directory) return refuse();
  const dir=lstatSync(directory);
  if(!dir.isDirectory() || (dir.mode&0o077)!==0 || ![uid,0].includes(dir.uid)) return refuse();
  const fd=openSync(resolve(directory,"jkc-"+kind+".json"),constants.O_RDONLY|constants.O_NOFOLLOW|constants.O_NONBLOCK);
  try{
    const stat=fstatSync(fd);
    if(!stat.isFile() || stat.nlink!==1 || (stat.mode&0o377)!==0 || stat.uid!==uid ||
        stat.size<2 || stat.size>16384) return refuse();
    const bytes=readFileSync(fd);
    try{return temporaryProvider(JSON.parse(bytes.toString("utf8")),kind);}
    finally{bytes.fill(0);}
  } finally{closeSync(fd);}
}

export async function start(){
  const kind=service(process.argv.slice(2),process.env.JKC_ADAPTER);
  if(process.platform!=="linux" || process.versions.node.split(".")[0]!=="24" ||
     process.env.NODE_DEBUG || process.env.DEBUG || process.env.NODE_TLS_REJECT_UNAUTHORIZED==="0" ||
     process.execArgv.some(arg=>arg.includes("inspect"))) return refuse();
  const provider=readProtected(kind);
  const region=process.env.JKC_REGION??"";
  const options=await sdkClients(kind==="mail"
    ? {mail:{sender:process.env.JKC_MAIL_SENDER??"",regionId:region,provider}}
    : {storage:{region,bucket:process.env.JKC_OSS_BUCKET??"",provider}});
  const server=listen(options,provider.valid);
  server.once("listening",()=>console.log("adapter ready"));
  const stop=()=>server.close();
  process.once("SIGTERM",stop);
  process.once("SIGINT",stop);
}

if(process.argv[1] && import.meta.url===pathToFileURL(resolve(process.argv[1])).href){
  const failed=()=>{console.error("adapter refused or unavailable");process.exit(1);};
  process.on("uncaughtException",failed);
  process.on("unhandledRejection",failed);
  start().catch(failed);
}
