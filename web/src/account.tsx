import { Rules } from "./rules";
import {
  useEffect,
  useRef,
  useState,
  type FormEvent,
  type ReactNode,
} from "react";
import { Identity, Management, Closure } from "./profile";
import { X } from "lucide-react";
import { z } from "zod";
import {
  Failure,
  changeWatch,
  localCodes,
  message,
  request,
  session,
  watchlist,
  type Session,
} from "./api";

export function Modal({
  title,
  close,
  children,
}: {
  title: string;
  close?: () => void;
  children: ReactNode;
}) {
  const ref = useRef<HTMLDialogElement>(null);
  useEffect(() => {
    const el = ref.current!;
    el.showModal();
    return () => el.close();
  }, []);
  return (
    <dialog
      ref={ref}
      aria-label={title}
      onCancel={(e) => {
        e.preventDefault();
        close?.();
      }}
    >
      <div className="line">
        <h2>{title}</h2>
        {close && (
          <button aria-label="关闭" onClick={close}>
            <X />
          </button>
        )}
      </div>
      {children}
    </dialog>
  );
}
export const terms = (
  <>
    <a href="/pages/agreement.html" target="_blank" rel="noopener">
      用户协议
    </a>{" "}
    和{" "}
    <a href="/pages/privacy.html" target="_blank" rel="noopener">
      隐私政策
    </a>
  </>
);
function save(codes: string[]) {
  localStorage.setItem("lof_favorites", JSON.stringify(codes));
}
export function useAccount() {
  const [auth, setAuth] = useState<Session>(),
    [guest, setGuest] = useState(localCodes),
    [cloud, setCloud] = useState<string[] | null>(null);
  const [busy, setBusy] = useState(false),
    [notice, say] = useState("");
  const active = useRef<Session>(undefined);
  function clear() {
    active.current = undefined;
    setAuth(undefined);
    setCloud(null);
    setGuest(localCodes());
    setBusy(false);
  }
  useEffect(() => {
    function sync() {
      setGuest(localCodes());
    }
    window.addEventListener("storage", sync);
    return () => window.removeEventListener("storage", sync);
  }, []);
  useEffect(() => {
    if (!auth) return;
    const id = setTimeout(
      () => {
        clear();
        say("登录已过期，已切换为本机自选");
      },
      Date.parse(auth.expires_at) - Date.now(),
    );
    return () => clearTimeout(id);
  }, [auth]);
  function fail(e: unknown, who: Session) {
    if (who !== active.current) return;
    if (e instanceof Failure && e.status === 401) clear();
    say(message(e));
  }
  async function load(who: Session, move = false) {
    active.current = who;
    setAuth(who);
    setCloud(null);
    setBusy(true);
    say("");
    try {
      let values = await watchlist(who);
      if (active.current !== who) return;
      if (move && guest) {
        for (const value of guest) {
          if (active.current !== who) return;
          if (!values.includes(value)) await changeWatch(who, value, false);
        }
        values = await watchlist(who);
        if (active.current !== who) return;
        const current = localCodes();
        if (!current || guest.some((c) => !values.includes(c)))
          throw new Failure(502);
        const keep = current.filter((c) => !guest.includes(c));
        save(keep);
        setGuest(keep);
      }
      setCloud(values);
    } catch (e) {
      fail(e, who);
      if (move && active.current === who)
        say("未能完成移入，本机副本已保留，请重新同步并核对云端自选。");
    } finally {
      if (active.current === who) setBusy(false);
    }
  }
  const codes = auth ? cloud : guest;
  async function toggle(value: string) {
    if (busy || !codes) return;
    const remove = codes.includes(value),
      next = remove ? codes.filter((c) => c !== value) : [...codes, value];
    say("");
    if (!auth) {
      try {
        save(next);
        setGuest(next);
      } catch {
        say("无法写入本机自选，请检查浏览器存储权限");
      }
      return;
    }
    setBusy(true);
    try {
      await changeWatch(auth, value, remove);
      if (active.current === auth) setCloud(next);
    } catch (e) {
      fail(e, auth);
    } finally {
      if (active.current === auth) setBusy(false);
    }
  }
  async function logout() {
    setBusy(true);
    try {
      z.object({ logged_out: z.literal(true) }).parse(
        (await request("auth/logout", { auth, method: "POST" })).data,
      );
      say("");
    } catch {
      say("已清除本机会话，未能确认服务器撤销状态");
    } finally {
      clear();
    }
  }
  return {
    clear,
    auth,
    guest,
    codes,
    notice,
    say,
    toggle,
    busy,
    logout,
    load,
    fail,
  };
}
export const settings = z.object({
  dark_mode: z.enum(["dark", "light", "auto"]),
  page_size: z.number().int().min(10).max(100),
  show_suspended: z.boolean(),
  default_page: z.string(),
  columns_config: z.unknown(),
});
export type Settings = z.infer<typeof settings>;
type Account = ReturnType<typeof useAccount>;
export function Profile({
  account,
  close,
  apply,
}: {
  account: Account;
  close: () => void;
  apply: (s: Settings) => void;
}) {
  const auth = account.auth!;
  function finish(notice: string) {
    account.clear();
    account.say(notice);
    close();
  }
  const [prefs, setPrefs] = useState<Settings>(),
    [status, set] = useState(""),
    [busy, wait] = useState(false);
  useEffect(() => {
    const c = new AbortController();
    request("settings", { auth, signal: c.signal })
      .then((r) => setPrefs(settings.parse(r.data)))
      .catch((e) => {
        if (!c.signal.aborted) set(message(e));
      });
    return () => c.abort();
  }, [auth]);
  async function submit(e: FormEvent) {
    e.preventDefault();
    wait(true);
    set("");
    try {
      const saved = settings.parse(
        (await request("settings", { method: "PUT", auth, body: prefs })).data,
      );
      apply(saved);
      set("偏好已保存");
    } catch (e) {
      set(message(e));
      if (e instanceof Failure && e.status === 401) account.fail(e, auth);
    } finally {
      wait(false);
    }
  }
  return (
    <Modal title="用户中心" close={close}>
      <p>{auth.user.email}</p>
      <p>云端自选 · {account.codes?.length ?? "—"} 只　刷新页面后需重新登录</p>
      <Rules auth={auth} fail={account.fail} />
      {auth.user.role === "admin" && (
        <Management auth={auth} finish={finish} fail={account.fail} />
      )}
      <Identity auth={auth} fail={account.fail} />
      {prefs && (
        <form onSubmit={submit}>
          <label>
            登录后默认板块
            <select
              value={prefs.default_page}
              onChange={(e) =>
                setPrefs({ ...prefs, default_page: e.target.value })
              }
            >
              <option value="lof">LOF 基金</option>
              <option value="etf">ETF 基金</option>
              <option value="favorites">我的自选</option>
              {!["lof", "etf", "favorites"].includes(prefs.default_page) && (
                <option value={prefs.default_page}>保留原设置</option>
              )}
            </select>
          </label>
          <label>
            每页显示
            <select
              value={prefs.page_size}
              onChange={(e) =>
                setPrefs({ ...prefs, page_size: +e.target.value })
              }
            >
              {[...new Set([10, 20, 50, 100, prefs.page_size])].map((n) => (
                <option value={n} key={n}>
                  {n} 条
                </option>
              ))}
            </select>
          </label>
          <label>
            <input
              type="checkbox"
              checked={prefs.dark_mode === "dark"}
              onChange={() =>
                setPrefs({
                  ...prefs,
                  dark_mode: prefs.dark_mode === "dark" ? "light" : "dark",
                })
              }
            />{" "}
            深色模式
          </label>
          <label>
            <input
              type="checkbox"
              checked={prefs.show_suspended}
              onChange={() =>
                setPrefs({ ...prefs, show_suspended: !prefs.show_suspended })
              }
            />{" "}
            显示停牌基金
          </label>
          <button disabled={busy} className="primary">
            保存偏好
          </button>
        </form>
      )}
      <p role="status">{status}</p>
      <p>
        <a href="/pages/privacy.html" target="_blank" rel="noopener">
          管理个人资料与申请注销
        </a>
      </p>
      <button
        disabled={busy || account.busy}
        onClick={() => {
          void account.logout();
          close();
        }}
      >
        退出登录
      </button>
      {auth.user.role !== "admin" && <Closure auth={auth} finish={finish} />}
    </Modal>
  );
}
const modes = {
  login: "登录",
  register: "注册",
  recover: "找回密码",
  reset: "重置密码",
  verify: "验证邮箱",
};
export function Login({
  account,
  close,
}: {
  account: Account;
  close: () => void;
}) {
  const [mode, change] = useState<keyof typeof modes>(
      location.hash === "#/verify"
        ? "verify"
        : location.hash === "#/reset"
          ? "reset"
          : "login",
    ),
    [status, set] = useState(""),
    [busy, wait] = useState(false);
  const signing = mode === "register" || mode === "login";
  async function submit(e: FormEvent<HTMLFormElement>) {
    e.preventDefault();
    wait(true);
    set("");
    const form = new FormData(e.currentTarget),
      email = String(form.get("email")).trim(),
      password = form.get("password");
    try {
      const { data } = await request("auth/" + mode, {
        method: "POST",
        body:
          mode === "recover"
            ? { email }
            : mode === "reset" || mode === "verify"
              ? { token: form.get("token"), password }
              : { email, password },
      });
      if (
        mode === "register" &&
        z
          .object({
            accepted: z.literal(true),
            verification_required: z.literal(true),
          })
          .safeParse(data).success
      ) {
        change("verify");
        set("已登记验证请求，邮件服务可能尚未开通。收到验证码后请设置密码。");
      } else if (mode === "verify") {
        z.object({ verified: z.literal(true) }).parse(data);
        change("login");
        set("验证通过，请登录");
      } else if (signing) {
        const who = session.parse(data);
        void account.load(who, form.has("move"));
        close();
      } else if (mode === "recover") {
        z.object({ accepted: z.literal(true) }).parse(data);
        change("reset");
        set("请求已登记。邮件服务可能尚未开通，收到重置码后可在此输入。");
      } else {
        z.object({ reset: z.literal(true) }).parse(data);
        change("login");
        set("密码已更新，请重新登录");
      }
    } catch (e) {
      set(
        e instanceof Failure && e.status === 401
          ? mode === "login"
            ? "邮箱或密码不正确"
            : "验证信息无效或已过期"
          : e instanceof Failure && e.status === 403 && mode === "register"
            ? "注册暂未开放"
            : message(e),
      );
    } finally {
      wait(false);
    }
  }
  return (
    <Modal title={modes[mode] + "金快查"} close={busy ? undefined : close}>
      <form key={mode} onSubmit={submit}>
        {mode !== "reset" && mode !== "verify" ? (
          <label>
            邮箱
            <input
              required
              name="email"
              type="email"
              autoComplete="username"
              onChange={(e) => {
                const move = e.currentTarget.form?.elements.namedItem("move");
                if (move instanceof HTMLInputElement) move.checked = false;
              }}
            />
          </label>
        ) : (
          <label>
            {mode === "verify" ? "邮箱验证码" : "重置码"}
            <input required type="password" name="token" autoComplete="off" />
          </label>
        )}
        {mode !== "recover" && (
          <label>
            {mode === "reset" || mode === "verify" ? "新密码" : "密码"}
            <input
              required
              name="password"
              type="password"
              minLength={mode === "login" ? 1 : 12}
              maxLength={128}
              placeholder={mode === "login" ? "请输入密码" : "12 至 128 个字符"}
              autoComplete={
                mode === "login" ? "current-password" : "new-password"
              }
            />
          </label>
        )}
        {mode === "login" && !!account.guest?.length && (
          <label>
            <input name="move" key={account.guest.join()} type="checkbox" />{" "}
            将本机 {account.guest.length}{" "}
            只自选移入此账号，核对成功后清除本机副本
          </label>
        )}
        {mode === "register" && (
          <p>注册需验证邮箱，收到验证码后请重新设置密码。</p>
        )}
        {mode === "register" && (
          <label>
            <input required type="checkbox" /> 我已阅读并同意 {terms}
          </label>
        )}
        <p role="status">{status}</p>
        <button className="primary" disabled={busy}>
          {busy ? "处理中…" : modes[mode]}
        </button>
      </form>
      <div className="line">
        {(Object.keys(modes) as (keyof typeof modes)[])
          .filter((m) =>
            mode === "login"
              ? m === "register" || m === "recover"
              : mode === "register"
                ? m === "login" || m === "verify"
                : mode === "recover"
                  ? m === "login" || m === "reset"
                  : m === "login",
          )
          .map((m) => (
            <button
              key={m}
              disabled={busy}
              onClick={() => {
                set("");
                change(m);
              }}
            >
              {modes[m]}
            </button>
          ))}
      </div>
    </Modal>
  );
}
