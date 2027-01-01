// Service adapter for the original classic application. No account SDK or public storage URL.
(function () {
  "use strict";
  if (window.JKCAccount) return;

  // Only anonymous capability reads can select a route. Each actual request is sent once.
  const root = location.origin + "/api/v1/";
  const alternate = "https://api.jinkuaicha.com/account-edge/v1/";
  const published = ["https://www.jinkuaicha.com","https://jinkuaicha.com"].includes(location.origin);
  const accountRoute = local => String(local).startsWith("edge:") ? alternate : root;
  let pendingRoute = null;
  async function available(base) {
    const controller = new AbortController();
    const timer = setTimeout(()=>controller.abort(),base===root?3500:5000);
    try {
      const r=await fetch(base+"auth/capabilities",{
        method:"GET",headers:{Accept:"application/json"},signal:controller.signal,
        mode:base===root?"same-origin":"cors",credentials:"omit",cache:"no-store",
        redirect:"error",referrerPolicy:"no-referrer"
      });
      if ([401,403,429].includes(r.status)) throw fail(r.status);
      if (r.status!==200 || (r.headers.get("content-type")||"").split(";")[0].trim().toLowerCase()!=="application/json") return false;
      const value=await r.json();
      return value?.code===0 && value.data?.mode==="accounts" &&
        ["registration","recovery","avatars"].every(k=>typeof value.data[k]==="boolean") &&
        !("token" in value) && !("token" in value.data);
    } catch(e) {
      if (e && [401,403,429].includes(e.status)) throw e;
      return false;
    } finally {clearTimeout(timer);}
  }
  function chooseAccountRoute(){
    need(published,403);
    if (!pendingRoute) pendingRoute=(async()=>{
      if (await available(root)) return root;
      if (await available(alternate)) return alternate;
      throw fail(503);
    })().finally(()=>{pendingRoute=null;});
    return pendingRoute;
  }
  const uuid = /^[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}$/;
  const six = /^[0-9]{6}$/;
  const binding = "jkc.classic.binding.v1";
  const remember = "jkc.classic.remember.v1";
  const keys = ["lof_favorites", "lof_darkMode", "lof_defaultPage", "lof_pageSize",
                "lof_showSuspended_v2", "lof_column_prefs_v1"];
  const guestKey = "jkc.classic.guest.v1";
  const errors = {
    400:"请检查所填的内容", 401:"身份验证失败，请重新登录或检查验证链接",
    403:"当前不允许此操作", 404:"未找到对应内容", 409:"账号状态已变化，请刷新后重试",
    413:"文件过大", 415:"图片格式不支持", 429:"操作过于频繁，请稍后再试",
    503:"此服务暂不可用，请稍后重试"
  };
  const fail = code => Object.assign(new Error(errors[code] || "账号服务暂时无法连接"), {status:code});
  const need = (ok, status=400) => { if (!ok) throw fail(status); };
  const get = id => document.getElementById(id);
  const at = (store, key) => { try { return store.getItem(key); } catch (_) { return null; } };
  function put(store, key, value) {
    try { if (value == null) store.removeItem(key); else store.setItem(key,value); }
    catch (_) { /* A blocked store never authorizes a write to an account. */ }
  }
  function parse(text, fallback) {
    try { return JSON.parse(text); } catch (_) { return fallback; }
  }
  // Remove the old remembered-password field without ever reading its value.
  put(localStorage,"sb_remember_pwd",null);
  let proof = /^#(verify|reset)=([a-f0-9]{64})$/.exec(location.hash);
  if (/^#(?:verify|reset)=/.test(location.hash)) {
    history.replaceState(null,"",location.pathname+location.search);
  }
  let session=null, restore=null, busy=false, epoch=0, rendered=null, fresh=null;
  let favWork=Promise.resolve(), settingsWork=Promise.resolve(), selection=0;
  const now = () => session && session.end>Date.now() ? session : null;
  function owner(id) {
    const current=now();
    need(current && current.user.id===id,401);
    return current;
  }
  const unchanged = current => need(current && current===now() && current.local===at(localStorage,binding),409);
  function rememberGuest() {
    if (at(localStorage,binding)) return;
    const values = keys.map(k=>at(localStorage,k));
    if (values.some(v=>v && v.length>262144)) throw fail(413);
    put(localStorage,guestKey,JSON.stringify(values));
  }
  function resetShared() {
    const values=parse(at(localStorage,guestKey),null);
    keys.forEach((k,i)=>put(localStorage,k,Array.isArray(values) ? values[i] : null));
    put(localStorage,guestKey,null);
    put(localStorage,binding,null);
    put(localStorage,remember,null);
    put(sessionStorage,binding,null);
  }
  function revokePicture() {
    if (rendered) URL.revokeObjectURL(rendered);
    rendered=null;
  }
  function conceal() {
    revokePicture();
    for (const id of ["accountEmail","accountNickname","accountMeta","adminUserList","accountAvatar"])
      if (get(id)) get(id).replaceChildren();
    for (const id of ["chPwdCurrent","chPwdNew","chPwdNew2","confirmPassword","authPassword","regPassword","regPasswordConfirm"])
      if (get(id)) get(id).value="";
    if (get("avatarPreviewImg")) get("avatarPreviewImg").removeAttribute("src");
    for (const id of ["profileEditModal","confirmModal","avatarPreviewModal","chPwdModal"])
      if (get(id)) get(id).style.display="none";
    if (window.AdminPanel) { AdminPanel._users=[]; AdminPanel._selected={}; }
    if (window.AccountPage) AccountPage._userId=null;
    if (window.Auth) Auth._updateUI(null);
    if (/^#\/(account|admin)(?:$|\/)/.test(location.hash)) location.hash="#/";
  }
  function clear(local=true) {
    const prev=session;
    session=null;
    epoch++; selection++;
    if (local && (!prev || prev.local===at(localStorage,binding))) resetShared();
    conceal();
  }
  window.addEventListener("storage", ev=>{
    if ((ev.key===binding || ev.key===null) && session && at(localStorage,binding)!==session.local) clear(false);
  });
  window.addEventListener("pagehide", revokePicture);
  window.addEventListener("pageshow", e=>{
    if (e.persisted && session) {
      if (at(localStorage,binding)!==session.local || !now()) clear(false);
      else if (location.hash==="#/account" && window.AccountPage) AccountPage._loadUser();
    }
  });
  async function request(path, method, body, current=null, image=false, selected=null) {
    need(location.protocol==="https:" && /^([a-z0-9/-]+)(\?after=[a-f0-9-]{36})?$/.test(path),403);
    need(published,403);
    const endpoint=current?accountRoute(current.local):(selected || await chooseAccountRoute());
    need(endpoint===root || endpoint===alternate,403);
    const direct=endpoint===alternate;
    const headers={Accept:image?"image/png":"application/json"};
    if (current) { unchanged(current); headers["X-JKC-Session"]=current.tag; }
    if (body!==undefined) {
      const binary=body instanceof Blob;
      headers["Content-Type"]=binary?"image/png":"application/json";
      if (!binary) body=JSON.stringify(body);
    }
    const controller=new AbortController();
    const timer=setTimeout(()=>controller.abort(),12000);
    try {
      const res=await fetch(endpoint+path,{method,headers,body,signal:controller.signal,cache:"no-store",
        credentials:direct?"include":"same-origin",redirect:"error",mode:direct?"cors":"same-origin",referrerPolicy:"no-referrer"});
      if (current) unchanged(current);
      if (!res.ok) throw fail(res.status);
      const type=(res.headers.get("content-type")||"").split(";")[0].trim().toLowerCase();
      if (image) {
        need(type==="image/png",503);
        const blob=await res.blob();
        need(blob.size>0 && blob.size<=1200000,503);
        unchanged(current);
        return blob;
      }
      need(type==="application/json",503);
      const json=await res.json();
      if (current) unchanged(current);
      need(json && json.code===0 && "data" in json && json.data!==null &&
           !("token" in Object(json.data)) && !("token" in json),503);
      return json.data;
    } catch(e) { throw e && Number.isInteger(e.status) ? e : fail(503); }
    finally { clearTimeout(timer); }
  }
  function userShape(u) {
    need(u && uuid.test(u.id) && typeof u.email==="string" &&
         ["admin","user"].includes(u.role) && typeof u.nickname==="string",503);
    return Object.freeze({id:u.id,email:u.email,nickname:u.nickname,role:u.role,
      created_at:u.created_at,last_sign_in_at:u.last_sign_in_at,has_avatar:u.has_avatar===true});
  }
  function accept(user,data,local) {
    const end=Date.parse(data.expires_at);
    need(uuid.test(data.session_id) && Number.isFinite(end) && end>Date.now(),401);
    session={user:userShape(user),tag:data.session_id,end,local};
    return session.user;
  }
  async function getSession() {
    if (!now() && session) clear();
    if (now()) return {data:{session:{user:session.user}}};
    const active=at(localStorage,binding);
    if (!active || (at(localStorage,remember)!=="1" && at(sessionStorage,binding)!==active))
      return {data:{session:null}};
    if (!restore) {
      const generation=epoch;
      restore=request("auth/me","GET",undefined,null,false,accountRoute(active)).then(u=>{
        if (generation===epoch && active===at(localStorage,binding)) accept(u,u,active);
      }).catch(err=>{
        if (err.status===401 && generation===epoch && active===at(localStorage,binding)) clear();
      }).finally(()=>{restore=null;});
    }
    await restore;
    return {data:{session:now()?{user:session.user}:null}};
  }
  async function login({email,password},save) {
    need(!busy,409);
    busy=true;
    const before=at(localStorage,binding);
    const seq=++epoch;
    try {
      const endpoint=await chooseAccountRoute();
      need(seq===epoch && at(localStorage,binding)===before,409);
      const data=await request("auth/login","POST",{email,password},null,false,endpoint);
      need(seq===epoch && at(localStorage,binding)===before,409);
      const local=(endpoint===alternate?"edge:":"")+crypto.randomUUID();
      rememberGuest();
      const user=accept(data.user,data,local);
      put(localStorage,binding,local);
      put(sessionStorage,binding,local);
      put(localStorage,remember,save?"1":null);
      put(localStorage,"sb_remember_email",save?user.email:null);
      unchanged(session);
      keys.forEach(k=>put(localStorage,k,null));
      put(localStorage,"lof_favorites","[]");
      selection++; revokePicture();
      return {data:{user}};
    } finally { busy=false; }
  }
  async function logout() {
    const cur=session;
    if (!cur) return;
    try { await request("auth/logout","POST",undefined,cur); }
    catch(e) { if (e.status!==401) throw e; }
    if (cur===session) clear();
  }
  async function action(kind,data,id) {
    const cur=owner(id);
    const res=await request("auth/"+kind,"POST",data,cur);
    need(kind==="password"?res.changed:res.closed,503);
    clear();
  }
  async function edit(nickname,id) {
    const cur=owner(id);
    const profile=userShape(await request("auth/me","PATCH",{nickname},cur));
    need(profile.id===id,409);
    cur.user=profile;
    return profile;
  }
  async function avatar(id) {
    const cur=owner(id);
    if (!cur.user.has_avatar) return null;
    const blob=await request("auth/avatar","GET",undefined,cur,true);
    revokePicture();
    rendered=URL.createObjectURL(blob);
    return rendered;
  }
  async function upload(file,id) {
    const cur=owner(id);
    need(file.size<=204800 && ["image/png","image/gif","image/webp","image/jpeg"].includes(file.type),415);
    const image=await createImageBitmap(file);
    const canvas=document.createElement("canvas");
    try {
      need(image.width && image.height && image.width*image.height<=16777216,413);
      const scale=Math.min(1,512/Math.max(image.width,image.height));
      canvas.width=Math.max(1,Math.round(image.width*scale));
      canvas.height=Math.max(1,Math.round(image.height*scale));
      canvas.getContext("2d").drawImage(image,0,0,canvas.width,canvas.height);
    } finally { image.close(); }
    const png=await new Promise(resolve=>canvas.toBlob(resolve,"image/png"));
    need(png && png.size<=1200000,413);
    const r=await request("auth/avatar","PUT",png,cur);
    need(r.has_avatar===true,503);
    cur.user=Object.freeze({...cur.user,has_avatar:true});
    return avatar(id);
  }

  // Keep writes on the session that initiated them, including when a second
  // tab logs out or switches accounts while a request is in flight.
  const guestAdds=new Set();
  let changed=0;
  function queued(kind, operation) {
    const work=kind==="favorites"?favWork:settingsWork;
    const cur=now();
    if (!cur) return Promise.resolve(null);
    const next=work.then(()=>{unchanged(cur); return operation(cur);});
    const release=next.catch(()=>{});
    if (kind==="favorites") favWork=release; else settingsWork=release;
    return next;
  }
  async function cloudCodes(cur) {
    const rows=await request("watchlist","GET",undefined,cur);
    need(Array.isArray(rows) && rows.length<=10000 && rows.every(r=>six.test(r.fund_code)),503);
    return rows.map(r=>r.fund_code);
  }
  async function updateFavorite(cur,code,add) {
    need(typeof code==="string" && six.test(code));
    const result=add?await request("watchlist","POST",{fund_code:code},cur)
                    :await request("watchlist/"+code,"DELETE",undefined,cur);
    need(result.fund_code===code,503);
  }
  function toggle(code,add) {
    if (typeof code!=="string" || !six.test(code)) return Promise.resolve(false);
    if (!now()) {
      if (!at(localStorage,binding)) {
        if (add) guestAdds.add(code); else guestAdds.delete(code);
      }
      return Promise.resolve(false);
    }
    changed++;
    return queued("favorites",async cur=>{
      try { await updateFavorite(cur,code,add); return true; }
      catch (_) {
        // Absent confirmation, re-read authoritative state. Never re-POST to
        // resolve an ambiguous response and never treat failure as success.
        const confirmed=await cloudCodes(cur);
        unchanged(cur);
        put(localStorage,"lof_favorites",JSON.stringify(confirmed));
        return false;
      }
    }).catch(()=>false);
  }
  const favorites={
    pullAndMerge(manual=false) {
      return queued("favorites",async cur=>{
        const before=changed;
        const cloud=new Set(await cloudCodes(cur));
        const local=parse(at(localStorage,"lof_favorites"),[]);
        const add=new Set(guestAdds);
        if (manual && Array.isArray(local)) for (const code of local) if (six.test(code)) add.add(code);
        for (const code of add) {
          if (!cloud.has(code)) { await updateFavorite(cur,code,true); cloud.add(code); }
          guestAdds.delete(code);
        }
        unchanged(cur);
        const list=Array.from(cloud);
        if (changed===before) put(localStorage,"lof_favorites",JSON.stringify(list));
        return list;
      });
    },
    addToCloud:code=>toggle(code,true),
    removeFromCloud:code=>toggle(code,false),
    getCount:()=>queued("favorites",cur=>cloudCodes(cur).then(codes=>codes.length))
  };
  function settingsShape(p) {
    need(p && ["light","dark","auto"].includes(p.dark_mode) &&
      typeof p.default_page==="string" && /^[a-zA-Z0-9_-]{1,64}$/.test(p.default_page) &&
      Number.isInteger(p.page_size) && p.page_size>=10 && p.page_size<=100 &&
      typeof p.show_suspended==="boolean" && typeof p.columns_config==="object");
    return p;
  }
  const settings={
    pullFromCloud() {
      const version=selection;
      return queued("settings",async cur=>{
        const p=settingsShape(await request("settings","GET",undefined,cur));
        unchanged(cur);
        if (version!==selection) return;
        const vals=[p.dark_mode,p.default_page,String(p.page_size),p.show_suspended?"1":"0",
                    p.columns_config?JSON.stringify(p.columns_config):null];
        vals.forEach((v,i)=>put(localStorage,keys[i+1],v));
        if (get("accountDarkMode")) get("accountDarkMode").value=p.dark_mode;
        return p;
      }).catch(()=>null);
    },
    pushToCloud() {
      selection++;
      const [mode,page,size,suspended,columns]=keys.slice(1).map(k=>at(localStorage,k));
      return queued("settings",cur=>request("settings","PUT",settingsShape({
        dark_mode:mode||"light",default_page:page||"lof",page_size:Number(size)||20,
        show_suspended:suspended==="1",columns_config:parse(columns,null)
      }),cur)).catch(()=>null);
    }
  };
  function sync() {
    if (!now()) return;
    favorites.pullAndMerge().catch(()=>{});
    settings.pullFromCloud();
  }
  async function adminList(filter,status) {
    const cur=now();
    need(cur?.user.role==="admin",403);
    const users=[];
    let after="";
    for (let page=0;page<2;page++) {
      const chunk=await request("admin/users"+(after?"?after="+after:""),"GET",undefined,cur);
      need(Array.isArray(chunk) && chunk.length<=50,503);
      for (const u of chunk) {
        need(uuid.test(u.id) && u.id>after && ["user","admin"].includes(u.role)
              && ["active","pending","banned","closed"].includes(u.state),503);
        after=u.id;
        if (u.state==="closed" || (status!=="all" && status!==u.state)) continue;
        if (filter && !(String(u.email||"")+" "+u.nickname).toLowerCase().includes(filter.toLowerCase())) continue;
        users.push({id:u.id,email:u.email||"-",nickname:u.nickname||"",role:u.role,status:u.state,
                    created_at:u.created_at,last_login:u.last_login});
      }
      if (chunk.length<50) break;
    }
    return users.sort((a,b)=>Date.parse(b.created_at)-Date.parse(a.created_at));
  }
  function adminWrite(ids,action,done) {
    const cur=now();
    need(cur?.user.role==="admin" && ids.length>0 && ids.length<=100 &&
      ids.every(id=>uuid.test(id)) && ["ban","unban","promote"].includes(action),403);
    const modal=get("confirmModal"),ok=get("confirmOkBtn"),pass=get("confirmPassword");
    const error=get("confirmError"),email=get("confirmEmail");
    get("confirmTitle").textContent="确认身份";
    get("confirmMsg").textContent="请输入当前管理员的密码。";
    get("confirmExtra").style.display="";
    email.value=cur.user.email; email.readOnly=true; pass.value="";
    error.style.display="none"; modal.style.display="flex";
    function close() {
      email.value=""; email.readOnly=false; pass.value="";
      modal.style.display="none"; ok.onclick=null; get("confirmCancelBtn").onclick=null;
    }
    get("confirmCancelBtn").onclick=close;
    ok.onclick=async()=>{
      if (ok.disabled || !pass.value) return;
      ok.disabled=true;
      const current_password=pass.value;
      pass.value="";
      let count=0;
      try {
        for (const id of ids) {
          await request("admin/users/"+id,"POST",{action,current_password},cur);
          count++;
        }
        close();
      } catch (e) {
        error.style.display=""; error.textContent="已处理 "+count+" 项。"+e.message;
        ok.onclick=close;
      } finally {ok.disabled=false;done();}
    };
  }
  function newPassword(value) {
    if (Array.from(value).length<12 || Array.from(value).length>128)
      throw new Error("密码应为 12 至 128 个字符");
  }
  function completeLink(auth) {
    if (!proof) return;
    const match=proof; proof=null;
    const dialog=get("chPwdModal"),title=dialog.querySelector("h3"),row=get("chPwdCurrent").closest(".form-group");
    const close=get("chPwdClose"),save=get("chPwdSave"),error=get("chPwdError"),text=title.textContent;
    const pass=get("chPwdNew"),again=get("chPwdNew2");
    const mode=match[1];
    const cancel=e=>{e.stopImmediatePropagation();if (!save.disabled) finish();};
    function finish() {
      dialog.style.display="none"; title.textContent=text; row.style.display="";
      close.removeEventListener("click",cancel,true);
      save.removeEventListener("click",submit,true);
      pass.value="";again.value="";match.fill("");
    }
    async function submit(e) {
      e.stopImmediatePropagation();
      if (save.disabled) return;
      save.disabled=true;
      try {
        newPassword(pass.value);
        if (pass.value!==again.value) throw new Error("两次新密码不一致");
        const r=await request("auth/"+mode,"POST",{token:match[2],password:pass.value});
        need(mode==="verify"?r.verified:r.reset,503);
        finish();
        if (mode==="reset" && session) clear();
        auth.open("login");
      } catch(err) { error.style.display="";error.textContent=err.message; }
      finally { save.disabled=false; }
    }
    close.addEventListener("click",cancel,true);
    save.addEventListener("click",submit,true);
    error.style.display="none"; title.textContent=mode==="verify"?"确认注册":"重置密码";
    row.style.display="none"; dialog.style.display="flex";
    pass.value="";again.value="";pass.focus();
  }
  // The original lazy loader only preloads accounts on the landing page.
  // Restore bookmarked private routes without changing the existing router.
  function loadAccountEntry() {
    if (!proof && !/^#\/(admin|account)$/.test(location.hash)) return;
    if (!window.SPA || !SPA._loadScript) return;
    for (const js of /*account-scripts*/[]) SPA._loadScript(js).catch(()=>{});
  }
  document.addEventListener("DOMContentLoaded",loadAccountEntry,{once:true});
  window.addEventListener("hashchange",loadAccountEntry);
  window.JKCAccount=Object.freeze({
    auth:Object.freeze({
      get session(){return now()?{user:session.user}:null;},
      getSession,signInWithPassword:login,signOut:logout,
      async signUp({email,password}) {
        newPassword(password);
        const res=await request("auth/register","POST",{email,password});
        need(res.accepted===true,503); return {data:res};
      },
      async resetPasswordForEmail(email) {
        const res=await request("auth/recover","POST",{email});
        need(res.accepted===true,503); return {data:res};
      }
    }),
    avatar,upload,edit,settings,favorites,sync,completeLink,adminList,adminWrite,
    current:id=>now()?.user.id===id,
    async change(id,current_password,password) {
      newPassword(password);
      return action("password",{current_password,password},id);
    },
    async close(id,email,current_password) {
      need(owner(id).user.email===email.trim().toLowerCase(),401);
      return action("close",{confirm:true,current_password},id);
    }
  });
})();
