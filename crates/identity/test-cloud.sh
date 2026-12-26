#!/bin/bash
# Offline disposable Linux test. Supply verified archives and local test builds only.
set -euo pipefail
if [[ $# != 5 || "$(id -u)" != 0 || "$(readlink /proc/self/ns/mnt)" == "$(readlink /proc/1/ns/mnt)" || "$(readlink /proc/self/ns/net)" == "$(readlink /proc/1/ns/net)" ]]; then
  echo 'Needs a private mount + network namespace, PG14 txz, Node24 tgz, node_modules tar, accounts server, mail binary.' >&2
  exit 2
fi
root=$(realpath "$(dirname "$0")")
pg=$(realpath "$1")
node=$(realpath "$2")
modules=$(realpath "$3")
web=$(realpath "$4")
batch=$(realpath "$5")
mount --make-rprivate /
mount -t tmpfs -o size=400m,mode=755 tmpfs /run
ip link set lo up
[[ $(ip -o link show | wc -l) == 1 ]]
d=/run/fixture
install -d -m 0755 "$d" /run/jkc-status
install -d -m 0700 -o daemon "$d/data"
install -d -m 0750 -o daemon -g nogroup /run/jkc-identity
install -d -m 0750 -o nobody -g nogroup /run/jkc-private
install -d -m 0700 -o nobody /run/jkc-mail
tar -xJf "$pg" -C "$d" --no-same-owner
tar -xzf "$node" -C "$d" --no-same-owner --strip-components=2 package/bin/node
install -m 0755 "$web" "$d/server"
install -m 0755 "$batch" "$d/mail"
install -m 0644 "$root/cloud/"{adapters.ts,start.ts,package.json} "$d/"
tar -xf "$modules" --no-same-owner -C "$d" node_modules && chmod -R a+rX "$d/node_modules"
echo fixture_installed
cd "$d"
pguser(){ setpriv --reuid=daemon --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin LD_LIBRARY_PATH="$d/lib" "$@"; }
pguser bin/initdb -D data --no-locale --encoding=UTF8 -U fixture_owner -A peer >/dev/null
printf '%s\n' 'CREATE ROLE jkc_mail LOGIN NOINHERIT CONNECTION LIMIT 1;' 'CREATE ROLE jkc_accounts LOGIN NOINHERIT CONNECTION LIMIT 2;' 'CREATE DATABASE jkc_identity;' | pguser bin/postgres --single -D data postgres >/dev/null
{
  sed -e '/^--/d' "$root"/migrations/000{1_identity,2_management,3_sync_mail}.sql | tr '\n' ' '
  echo
  cat <<'SQL'
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE ON SCHEMA jkc_identity TO jkc_accounts,jkc_mail;
GRANT SELECT(id,email,state) ON jkc_identity.accounts TO jkc_mail;
GRANT SELECT,UPDATE(digest,expires_at,attempts,next_attempt) ON jkc_identity.enrollment,jkc_identity.recovery TO jkc_mail;
GRANT SELECT(id,email,nickname,password_hash,state,role,avatar_id),INSERT(id,email,password_hash,state),UPDATE(nickname,avatar_id,password_hash,state,last_login) ON jkc_identity.accounts TO jkc_accounts;
GRANT SELECT,INSERT,UPDATE(expires_at),DELETE ON jkc_identity.sessions TO jkc_accounts;
GRANT SELECT,INSERT(fund_code,account_id),DELETE ON jkc_identity.watchlist TO jkc_accounts;
GRANT SELECT,INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO jkc_accounts;
GRANT SELECT(email,digest,expires_at,requested_at),INSERT(email),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.enrollment TO jkc_accounts;
GRANT SELECT(account_id,digest,expires_at,requested_at),INSERT(account_id),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.recovery TO jkc_accounts;
GRANT SELECT(account_id),INSERT(account_id,avatar_id) ON jkc_identity.account_closures TO jkc_accounts;
GRANT INSERT(event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions) ON jkc_identity.audit TO jkc_accounts;
SQL
} | pguser bin/postgres --single -D data jkc_identity >/dev/null
printf '%s\n' 'local jkc_identity jkc_mail peer map=test' 'local jkc_identity jkc_accounts peer map=test' 'local all all reject' >data/pg_hba.conf
printf '%s\n' 'test nobody jkc_mail' 'test www-data jkc_accounts' >data/pg_ident.conf
printf '%s\n' "listen_addresses=''" "unix_socket_directories='/run/jkc-identity'" "port=55439" "log_statement='none'" "log_min_error_statement='panic'" >>data/postgresql.conf
pguser bin/pg_ctl -D data -l data/fixture.log -w start
cleanup(){
  if [[ -n ${server_pid:-} ]];then kill "$server_pid" 2>/dev/null || true; wait "$server_pid" || true; fi
  if [[ -n ${mock_pid:-} ]];then kill "$mock_pid" 2>/dev/null || true; wait "$mock_pid" || true; fi
  pguser bin/pg_ctl -D data -m fast -w stop
}
trap cleanup EXIT
cat >flow.mjs <<'JS'
import {writeFileSync,existsSync} from 'node:fs';
import {randomUUID} from 'node:crypto';
import {execFile} from 'node:child_process';
import {promisify} from 'node:util';
import {once} from 'node:events';
import {listen,sdkClients} from './adapters.ts';
const call=promisify(execFile);
const since=new Date(Date.now()-1000).toISOString();
const provider={async getCredential(){return {accessKeyId:randomUUID(),accessKeySecret:randomUUID(),securityToken:randomUUID()}}};
const email=randomUUID()+'@example.invalid',password=randomUUID(),newPassword=randomUUID();
let stage='initialization',letter='',count=0;
function check(value){if(!value)throw Error();}
async function run(){
  const options=await sdkClients({mail:{regionId:'cn-hangzhou',sender:'sender@example.invalid',provider},
    storage:{region:'oss-cn-beijing',bucket:'synthetic-bucket',provider}});
  options.mail.client.callApi=async(params,request)=>{
    check(params.action==='SingleSendMail' && request.body.ToAddress===email);
    letter=request.body.TextBody.split('\n')[1];
    count++;
    return {statusCode:200,body:{}};
  };
  const files=new Map();
  options.storage.request=async p=>{
    check(p.object.startsWith('avatars/'));
    if(p.method==='PUT'){
      check(p.headers['x-oss-object-acl']==='private');
      files.set(p.object,p.content);
    }
    return {res:{status:200},data:files.get(p.object)};
  };
  console.log("mock initialized");
  stage="mail listen";
  const mail=listen({mail:options.mail},()=>true);
  stage="avatar listen";
  const avatar=listen({storage:options.storage},()=>true);
  stage="sockets";
  await Promise.all([once(mail,'listening'),once(avatar,'listening')]);
  const invoke=(kind,send=true)=>call('./mail',send?['--send',kind]:['--check'],
     {env:{JKC_MAIL_ONCE:kind,JKC_MAIL_SINCE:since},timeout:15000});
  stage='mail permission check';
  check((await invoke('check',false)).stdout.includes('queue_ready=true'));
  console.log("mail ready");
  let bearer;
  async function api(path,body,status=200,method='POST'){
    const headers={};
    if(bearer)headers.authorization='Bearer '+bearer;
    if(body)headers['content-type']=Buffer.isBuffer(body)?'image/png':'application/json';
    const res=await fetch('http://127.0.0.1:18194/api/v1/auth/'+path,{
       headers,method,body:Buffer.isBuffer(body)?body:JSON.stringify(body),signal:AbortSignal.timeout(6000)
    });
    if(res.status!==status){stage+=' status='+res.status;throw Error();}
    if(res.headers.get('content-type')==='image/png')return Buffer.from(await res.arrayBuffer());
    return (await res.json()).data;
  }
  stage='await synthetic server';
  for(let i=0;i<300;i++){
    try{const r=await fetch('http://127.0.0.1:18194/healthz');if(r.ok)break;}catch{}
    await new Promise(r=>setTimeout(r,100));
  }
  stage='reject writable marker';
  await api('register',{email,password},503);
  await api('recover',{email},503);
  writeFileSync('/run/jkc-mail/check-finished','');
  for(let i=0;i<100 && !existsSync('/run/jkc-status/test-ready');i++)await new Promise(r=>setTimeout(r,100));
  stage='registration request';
  check((await api('register',{email,password})).delivery==='queued_or_ignored');
  await api('login',{email,password},401);
  stage='verify batch';
  check((await invoke('verify')).stdout.includes('sent=1 failed=0') && count===1);
  check((await invoke('verify')).stdout.includes('sent=0 failed=0') && count===1);
  stage='verify and login';
  await api('verify',{token:letter,password});
  await api('verify',{token:letter,password},401);
  bearer=(await api('login',{email,password})).token;
  stage='avatar';
  const png=Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=','base64');
  await api('avatar',png,200,'PUT');
  check((await api('avatar',undefined,200,'GET')).subarray(0,8).equals(png.subarray(0,8)));
  stage='recovery request';
  check((await api('recover',{email})).delivery==='queued_or_ignored');
  stage='reset batch';
  check((await invoke('reset')).stdout.includes('sent=1 failed=0') && count===2);
  stage='reset and revoke';
  await api('reset',{token:letter,password:newPassword});
  await api('me',undefined,401,'GET');
  await api('login',{email,password},401);
  bearer=(await api('login',{email,password:newPassword})).token;
  check((await api('me',undefined,200,'GET')).has_avatar);
  await api('logout');
  check(files.size===1);
  console.log('verified=1 recovery=1 avatars=1 old_session_rejected=1');
}
run().then(()=>process.exit(0),e=>{console.error('synthetic flow failed at '+stage+" "+(e.stack?.match(/(?:flow.mjs|adapters.ts):\d+/g)??[]));process.exit(1)});
JS
umask 007
if setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin ./node start.ts >/dev/null 2>&1; then exit 1; fi
setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin ./node flow.mjs &
mock_pid=$!
for i in {1..900};do
  [[ -S /run/jkc-private/adapter.sock && -S /run/jkc-mail/adapter.sock ]] && break
  kill -0 "$mock_pid" || exit 1
  sleep .1
done
[[ -S /run/jkc-private/adapter.sock && -S /run/jkc-mail/adapter.sock ]]
install -m 0660 /dev/null /run/jkc-status/mail-ready
setpriv --reuid=www-data --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin \
  JKC_BIND=127.0.0.1:18194 JKC_SERVICE_MODE=accounts JKC_ALLOW_REGISTRATION=1 JKC_MAIL_QUEUE=enabled JKC_PRIVATE_AVATARS=local-sdk \
  DATABASE_URL='postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity' ./server &
server_pid=$!
for i in {1..500};do
  [[ -f /run/jkc-mail/check-finished ]] && break
  kill -0 "$mock_pid" || exit 1
  sleep .1
done
[[ -f /run/jkc-mail/check-finished ]]
chmod 0644 /run/jkc-status/mail-ready
touch /run/jkc-status/mail-ready /run/jkc-status/test-ready
wait "$mock_pid"
unset mock_pid
