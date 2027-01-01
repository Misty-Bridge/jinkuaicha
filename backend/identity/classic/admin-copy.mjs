// Only the read-only administrator interface. Do not surface an email from an accidental future API expansion.
export function adminCopy(files,hash){
  const html="classic.html",admin="js/admin.js",adapter="js/supabase.js";
  const prefix=name=>hash(files.get(name)).slice(0,16);
  const old=prefix(admin),oldAdapter=prefix(adapter);
  const set=(name,from,to)=>{
    const prior=files.get(name).toString();
    if(!prior.includes(from))throw Error("Unrecognized input: "+name);
    files.set(name,Buffer.from(prior.replaceAll(from,to)));
  };
  set(html,'class="admin-title">用户管理</h2>','class="admin-title">用户管理（只读）</h2>');
  set(html,'placeholder="搜索邮箱或昵称..."','placeholder="按昵称搜索"');
  set(html,'<th>邮箱</th><th>昵称</th>','<th>邮箱（已隐藏）</th><th>昵称</th>');
  for(const id of ["adminSelectAll","adminBanSelected","adminUnbanSelected"])set(html,'id="'+id+'"','id="'+id+'" disabled title="当前仅支持查看"');
  set(admin,"'共 ' + users.length + ' 位用户'","'匹配 ' + users.length + ' 位用户（仅查询前 100 条记录）'");
  set(admin,"class=\"admin-checkbox\" data-id=","class=\"admin-checkbox\" disabled data-id=");
  set(admin,"'邮箱,昵称,角色,状态,注册时间'","'邮箱（已隐藏）,昵称,角色,状态,注册时间'");
  set(admin,"[u.email, u.nickname","['已隐藏', u.nickname");
  set(admin,"self._escapeHtml(u.email)","'已隐藏'");
  const code=files.get(admin).toString();
  const start=code.indexOf("            var actions = '';");
  const stop=code.indexOf("            return '<tr data-id=",start);
  if(!(start>0&&stop>start))throw Error("Unknown table builder");
  files.set(admin,Buffer.from(code.slice(0,start)+"            var actions = '只读';\n"+code.slice(stop)));
  set(adapter,'(String(u.email||"")+" "+u.nickname).toLowerCase()','String(u.nickname||"").toLowerCase()');
  set(adapter,'email:u.email||"-",nickname:u.nickname','email:"已隐藏",nickname:u.nickname');
  set(adapter,'js/admin.js?v='+old,'js/admin.js?v='+prefix(admin));
  set(html,'js/admin.js?v='+old,'js/admin.js?v='+prefix(admin));
  set(html,'js/supabase.js?v='+oldAdapter,'js/supabase.js?v='+prefix(adapter));
}
