"""Build an independent account-adapter candidate from the pinned classic site's static files.

A new, empty destination is required. No existing configuration or provider
credentials are copied. Presentation, the SPA router and market JS stay intact.
"""
from pathlib import Path
import hashlib
import json
import os
import re
import sys

PINS = {
    'classic.html':'4db6d07118633d390f0380e5688eb4b1fc3b22fd3280330d926b56d4d64ba7d6',
    'js/auth.js':'45cf49f49e4810c6029d78276a4605165065e233ddcffe4870b61927fb8e934b',
    'js/account.js':'65c52c0c65bd956c87f3ad3fa59f8e9cf3b1b5dc81e24b8fcd0f56d279cea3d6',
    'js/admin.js':'18123b7d590593542c30323a8774be41cb8c891ee7ca2a319162a679f6fa8383',
    'js/favorites-sync.js':'58a7086b3c2d885698885b2d0d99235560daff776ca5747d67bc4163634541e8',
    'js/settings-sync.js':'3e96dc008c8bf82684495e02337a6635f9b3ce3a7d5ecb22527e996797ef3fff',
}
REPLACED = 'js/supabase.js'
PREFIX = Path(__file__).resolve().parent


def require(condition):
    if not condition:
        raise SystemExit("Unrecognized source, unsafe destination or invalid account patch")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def patch(source, name, changes):
    original=source.decode('utf-8')
    newline='\r\n' if '\r\n' in original else '\n'
    lines=original.splitlines()
    end=len(lines)+1
    for first,last,value in sorted(changes,reverse=True):
        require(0<first<=last<end)
        lines[first-1:last]=value.splitlines()
        end=first
    body='\n'.join(lines).replace('window._sb','window.JKCAccount')
    require('var '+name+' = {' in body)
    body=body.replace('var '+name+' = {','window.'+name+' = {',1)
    require(all(v not in body for v in ['window._sb','.from(','sb:ready','.rpc(','.storage.','sb_remember_pwd']))
    if name=="AccountPage":
        body+="\nif (location.hash==='#/account' && !AccountPage._inited) AccountPage.init();"
    if name=="AdminPanel":
        body+="\nif (location.hash==='#/admin') AdminPanel.init();"
    return ('(function () {\n    if (window.'+name+' || !window.JKCAccount) return;\n'
            +body+'\n})();\n').replace('\n',newline).encode()


def auth(src):
    return patch(src,'Auth',[
        (49,56,"""        self._restoreSession();"""),
        (60,61,"""        window.JKCAccount.auth.getSession().then(cb);"""),
        (73,82,"""            var savedEmail = localStorage.getItem('sb_remember_email');
            if (savedEmail) document.getElementById('authEmail').value = savedEmail;
            document.getElementById('authRemember').checked = localStorage.getItem('jkc.classic.remember.v1') === '1';"""),
        (91,91,"""        this._clearErrors();
        ['authPassword','regPassword','regPasswordConfirm'].forEach(function(id) {
            document.getElementById(id).value = '';
        });"""),
        (106,109,"""        try { await window.JKCAccount.auth.signOut(); }
        catch (e) { this._showError('authError', e.message); return; }"""),
        (155,165,"""            var res = await window.JKCAccount.auth.signInWithPassword(
                { email: email, password: pass }, document.getElementById('authRemember').checked);"""),
        (169,170,"""            window.JKCAccount.sync();"""),
        (189,200,"""            await window.JKCAccount.auth.signUp({ email: email, password: pass });
            {"""),
        (222,224,"""            await window.JKCAccount.auth.resetPasswordForEmail(email);"""),
        (226,226,"""            if (msg) { msg.style.display = ''; msg.textContent = '如该邮箱符合条件，您将收到重置链接'; }"""),
        (239,240,"""                window.JKCAccount.sync();"""),
        (244,256,""),
        (278,278,"""Auth.init();
window.JKCAccount.completeLink(Auth);""")
    ])


def account(src):
    return patch(src,'AccountPage',[
        (28,34,""),
        (52,52,"""        if (fileInput) fileInput.addEventListener('change', function () {
            var file = this.files[0]; this.value = ''; self._uploadAvatar(file);
        });"""),
        (79,79,"""                document.documentElement.classList.add(m === 'dark' ? 'dark-mode' : 'light-mode');
                window.JKCAccount.settings.pushToCloud();"""),
        (85,88,""),
        (95,104,"""            var profile = user;
            var nickname = profile.nickname || user.email.split('@')[0];
            var avatarUrl = null;
            try { avatarUrl = await window.JKCAccount.avatar(user.id); } catch (_) {}
            if (!window.JKCAccount.current(user.id)) return;
            document.getElementById('accountMeta').textContent = '';"""),
        (107,108,"""            var emailNode = document.getElementById('accountEmail');
            var nicknameNode = document.getElementById('accountNickname');
            // Let the flex item's minimum width account for soft breaks.
            // Never put a break character into the address, selection or form.
            emailNode.style.overflowWrap = nicknameNode.style.overflowWrap = 'anywhere';
            emailNode.textContent = user.email || '未知';
            nicknameNode.textContent = nickname;"""),
        (122,122,"""            if (!window.JKCAccount.current(this._userId)) location.hash = '#/';"""),
        (128,132,"""        var img = document.createElement('img');
        img.src = url || 'assets/default-avatar.jpg';
        img.alt = 'avatar'; img.style.cssText = 'width:56px;height:56px;border-radius:50%;object-fit:cover';
        el.replaceChildren(img);"""),
        (157,163,"""        try {
            var url = await window.JKCAccount.upload(file, this._userId);"""),
        (168,168,""),
        (185,185,"""            var edited = await window.JKCAccount.edit(nickname, this._userId);
            nickname = edited.nickname;"""),
        (213,219,"""            await window.JKCAccount.change(this._userId, cur, newP);
            this._closeChPwd();
            if (window.Auth) Auth.open('login');"""),
        (228,230,"""        try { await window.JKCAccount.auth.signOut(); }
        catch (e) { alert('退出失败：' + e.message); return; }"""),
        (254,254,"""            document.getElementById('confirmPassword').value = '';
            document.getElementById('confirmModal').style.display = 'none';"""),
        (265,268,"""                document.getElementById('confirmPassword').value = '';
                try {
                    await window.JKCAccount.close(self._userId,email,pass);"""),
        (285,285,"""            await FavoritesSync.pullAndMerge(true);"""),
        (299,301,"""            var id = this._userId;
            FavoritesSync.getCount().then(function (n) {
                if (window.JKCAccount.current(id) && Number.isInteger(n))
                    btn.textContent = '同步收藏 (本地 ' + localFavs + ' · 云端 ' + n + ' 只)';
            }).catch(function () {});"""),
        (307,307,"""        this._showConfirm('注销账户', '注销后无法再登录，资料将进入清理流程。请通过邮箱和密码确认身份。', true, async function () {"""),
        (309,311,""),
        (321,321,"")
    ])


def admin(src):
    return patch(src,'AdminPanel',[
        (10,10,""),
        (16,17,"""            if (session.data.session.user.role !== 'admin') { location.hash = '#/'; return; }"""),
        (47,54,"""        var users;
        try { users = await window.JKCAccount.adminList(search, status); }
        catch (_) { list.innerHTML = '<tr><td colspan="7" class="admin-empty">加载失败</td></tr>'; return; }"""),
        (74,74,"""            var statusLabel = u.status === 'active' ? '<span class="admin-badge admin-badge-active">正常</span>' :
                u.status === 'pending' ? '<span class="admin-badge">待验证</span>' :
                '<span class="admin-badge admin-badge-banned">已封禁</span>';"""),
        (79,79,"""            } else if (u.status === 'banned') {"""),
        (82,82,"""            if (u.role !== 'admin' && u.status === 'active') {"""),
        (123,126,"""        window.JKCAccount.adminWrite(ids, action, function () { self._loadUsers(); });"""),
        (131,132,"""        window.JKCAccount.adminWrite([id], 'ban', this._loadUsers.bind(this));"""),
        (137,138,"""        window.JKCAccount.adminWrite([id], 'unban', this._loadUsers.bind(this));"""),
        (143,144,"""        window.JKCAccount.adminWrite([id], 'promote', this._loadUsers.bind(this));"""),
        (150,150,"""            rows.push([u.email, u.nickname || '', u.role, u.status, u.created_at || ''].map(function (s) {
                s = String(s); if (/^\\s*[=+@-]/.test(s)) s = "'" + s;
                return '"' + s.replace(/"/g, '""') + '"';
            }).join(','));""")
    ])


def generate(src,dest):
    require(src.is_dir() and not dest.exists() and not dest.is_symlink()
            and src not in dest.parents and dest not in src.parents)
    files={name:src/name for name in PINS}
    require(all(f.is_file() and f.resolve()==f and digest(f.read_bytes())==PINS[n] for n,f in files.items()))
    paths={
        REPLACED:(PREFIX/'adapter.js').read_bytes().replace(b'\r\n',b'\n'),
        'js/auth.js':auth(files['js/auth.js'].read_bytes()),
        'js/account.js':account(files['js/account.js'].read_bytes()),
        'js/admin.js':admin(files['js/admin.js'].read_bytes()),
        'js/favorites-sync.js':b'var FavoritesSync = window.JKCAccount.favorites;\n',
        'js/settings-sync.js':b'var SettingsSync = window.JKCAccount.settings;\n',
    }
    entries=[file+'?v='+digest(body)[:16] for file,body in paths.items() if file!=REPLACED]
    require(paths[REPLACED].count(b'/*account-scripts*/[]')==1)
    paths[REPLACED]=paths[REPLACED].replace(b'/*account-scripts*/[]',json.dumps(entries).encode())
    html=files['classic.html'].read_bytes().decode()
    for name,body in paths.items():
        path=name+'?v='+digest(body)[:16]
        html,n=re.subn(re.escape(name)+r'\?v=\d+',path,html)
        require(n==2)
    sdk='https://cdn.jsdelivr.net/npm/@supabase/supabase-js@2/dist/umd/supabase.min.js'
    require(html.count(sdk)==1)
    paths['classic.html']=html.replace(sdk,REPLACED+'?v='+digest(paths[REPLACED])[:16]).encode()
    os.umask(0o077)
    dest.mkdir(mode=0o700)
    for name,body in paths.items():
        out=dest/name
        out.parent.mkdir(exist_ok=True,parents=True)
        with out.open('xb') as f:
            f.write(body)


if __name__=='__main__':
    require(len(sys.argv)==3)
    generate(Path(sys.argv[1]).resolve(strict=True),Path(sys.argv[2]).resolve())
