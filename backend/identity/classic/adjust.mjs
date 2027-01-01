// Only the content of the existing account feedback elements changes. No CSS/layout changes.
export function feedback(files,hash) {
  const replace=(name,from,to)=>{
    const old=files.get(name).toString();
    if(!old.includes(from))throw new Error("Unrecognized baseline "+name);
    files.set(name,Buffer.from(old.replaceAll(from,to)));
  };
  const auth="js/auth.js",adapter="js/supabase.js",classic="classic.html";
  const prefix=name=>hash(files.get(name)).slice(0,16);
  const a=prefix(auth),b=prefix(adapter);
  replace(auth,"self._showError('regError', '');","document.getElementById('regError').style.display = 'none';\n                document.getElementById('regSuccess').textContent = '注册申请已提交，请留意验证邮件。';");
  replace(auth,"_register: async function () {","_register: async function () {\n        document.getElementById('regSuccess').style.display = 'none';");
  replace(auth,"_resetPassword: async function () {","_resetPassword: async function () {\n        document.getElementById('resetMsg').style.display = 'none';");
  replace(auth,"如该邮箱符合条件，您将收到重置链接","如该邮箱符合条件，请查收重置邮件。链接有效期为 20 分钟。未收到时，请先检查垃圾箱，30 分钟后可重新提交。");
  replace(classic,"激活邮件已发送","注册申请已提交");
  replace(classic,"邮件已发送到您填写的邮箱，<br>点击邮件内链接即可激活使用","如该邮箱符合注册条件，请查收验证邮件。<br>点击链接设置密码，完成注册。");
  replace(classic,"通常在 1-3 分钟内送达，高峰期可能略有延迟<br>如未收到请检查垃圾箱","链接有效期为 20 分钟。<br>未收到时，请先检查垃圾箱，30 分钟后可重新提交注册申请。");
  replace(adapter,"js/auth.js?v="+a,"js/auth.js?v="+prefix(auth));
  replace(classic,"js/auth.js?v="+a,"js/auth.js?v="+prefix(auth));
  replace(classic,"js/supabase.js?v="+b,"js/supabase.js?v="+prefix(adapter));
}
