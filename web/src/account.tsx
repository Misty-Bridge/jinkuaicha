import {
  useEffect,
  useRef,
  useState,
  type FormEvent,
  type ReactNode,
} from "react";

import { X } from "lucide-react";
import { z } from "zod";
import {
  Failure,
  changeWatch,
  code,
  localCodes,
  message,
  publicMarket,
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
    const opener = document.activeElement;
    el.showModal();
    return () => {
      el.close();
      if (
        opener instanceof HTMLElement &&
        opener.isConnected &&
        !document.querySelector("dialog[open]")
      )
        opener.focus({ preventScroll: true });
    };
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
    <a
      href="/pages/agreement.html"
      target="_blank"
      rel={publicMarket ? "noreferrer" : "noopener"}
    >
      用户协议
    </a>{" "}
    和{" "}
    <a
      href="/pages/privacy.html"
      target="_blank"
      rel={publicMarket ? "noreferrer" : "noopener"}
    >
      隐私政策
    </a>
  </>
);

// The static site shares an origin with /classic. Its watchlist must never
// read or overwrite the classic site's local or synced account data.
const marketKey = "jkc_public_favorites_v1";
function marketCodes() {
  try {
    const raw = localStorage.getItem(marketKey) ?? "[]";
    return [...new Set(code.array().parse(JSON.parse(raw)))];
  } catch {
    return null;
  }
}
export function useMarketFavorites() {
  const [codes, setCodes] = useState(marketCodes);
  const [notice, say] = useState("");
  useEffect(() => {
    function sync() {
      setCodes(marketCodes());
    }
    function changed(e: StorageEvent) {
      if (e.key === null || e.key === marketKey) sync();
    }
    window.addEventListener("storage", changed);
    window.addEventListener("pageshow", sync);
    return () => {
      window.removeEventListener("storage", changed);
      window.removeEventListener("pageshow", sync);
    };
  }, []);
  function toggle(value: string) {
    const current = marketCodes();
    if (!current || !code.safeParse(value).success) {
      setCodes(current);
      return;
    }
    const next = current.includes(value)
      ? current.filter((c) => c !== value)
      : [...current, value];
    try {
      localStorage.setItem(marketKey, JSON.stringify(next));
      setCodes(next);
      say("");
    } catch {
      say("无法保存本机自选，请检查浏览器存储权限");
    }
  }
  return {
    auth: undefined,
    busy: false,
    codes,
    notice,
    say,
    toggle,
    fail: (e: unknown) => say(message(e)),
  };
}

export function MarketAccount({
  close,
  count,
}: {
  close: () => void;
  count?: number;
}) {
  return (
    <Modal title="用户中心" close={close}>
      <h3>本机自选{count !== undefined && ` · ${count} 只`}</h3>
      <p>
        新版暂时只在当前浏览器保存自选。清除网站数据或更换设备后，无法在这里找回这些自选。
      </p>
      <p>
        账号服务和云端自选尚未切换到新版。要查看原账号和旧版自选，请前往旧版。
      </p>
      <div className="line">
        <a href="/classic" rel="noreferrer" referrerPolicy="no-referrer">
          前往旧版金快查
        </a>
        <button type="button" onClick={close}>
          继续查看行情
        </button>
      </div>
      <p className="muted">{terms}</p>
    </Modal>
  );
}
function save(codes: string[]) {
  localStorage.setItem("lof_favorites", JSON.stringify(codes));
}
const capabilities = z.object({
  mode: z.enum(["off", "identity", "accounts"]),
  registration: z.boolean(),
  recovery: z.boolean(),
  avatars: z.boolean(),
  management: z.boolean(),
  rules: z.boolean(),
});
const restricted: z.infer<typeof capabilities> = {
  mode: "identity",
  registration: false,
  recovery: false,
  avatars: false,
  management: false,
  rules: false,
};
export function useAccount(ready: boolean) {
  const [checking, setChecking] = useState(true);
  const [access, setAccess] = useState<typeof restricted>({
    ...restricted,
    mode: "off",
  });
  useEffect(() => {
    if (!ready) return;
    let controller: AbortController | undefined;
    function check() {
      controller?.abort();
      const c = new AbortController();
      controller = c;
      request("auth/capabilities", {
        signal: AbortSignal.any([c.signal, AbortSignal.timeout(4000)]),
      })
        .then(({ data }) => {
          if (!c.signal.aborted) {
            const a = capabilities.parse(data);
            setAccess(
              a.mode === "accounts" ? a : { ...restricted, mode: a.mode },
            );
          }
        })
        .catch(() => {
          if (!c.signal.aborted) setAccess(restricted);
        })
        .finally(() => {
          if (!c.signal.aborted) setChecking(false);
        });
    }
    check();
    window.addEventListener("online", check);
    return () => {
      controller?.abort();
      window.removeEventListener("online", check);
    };
  }, [ready]);

  const channel = useRef<BroadcastChannel | null>(null),
    generation = useRef(0);
  function announce() {
    channel.current?.postMessage("changed");
  }
  const [auth, setAuth] = useState<Session>(),
    [guest, setGuest] = useState(localCodes),
    [cloud, setCloud] = useState<string[] | null>(null);
  const [busy, setBusy] = useState(false),
    [notice, say] = useState("");
  const [syncStatus, syncStatusText] = useState("");
  const active = useRef<Session>(undefined);
  function clear() {
    generation.current++;
    active.current = undefined;
    setAuth(undefined);
    setCloud(null);
    syncStatusText("");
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
    if (!ready) return;
    if (access.mode === "off") {
      clear();
      return;
    }
    const bus =
      typeof BroadcastChannel === "function"
        ? new BroadcastChannel("jkc-account")
        : null;
    channel.current = bus;
    function suspend() {
      pending?.abort();
      pending = undefined;
      clear();
    }
    let pending: AbortController | undefined;
    async function restore() {
      if (!navigator.onLine || active.current?.token || pending) return;
      const controller = (pending = new AbortController());
      const rev = ++generation.current;
      try {
        const { data } = await request("auth/me", {
          signal: controller.signal,
        });
        if (
          controller.signal.aborted ||
          rev !== generation.current ||
          !navigator.onLine
        )
          return;
        const me = z
          .object({ expires_at: z.string(), session_id: z.string().uuid() })
          .parse(data);
        const who = session.parse({ ...me, user: data });
        if (Date.parse(who.expires_at) <= Date.now()) return clear();
        if (
          active.current?.session_id !== who.session_id ||
          active.current?.user.role !== who.user.role
        ) {
          clear();
          void load(who);
        }
      } catch (e) {
        if (
          !controller.signal.aborted &&
          rev === generation.current &&
          active.current?.session_id
        ) {
          clear();
          say(message(e));
        }
      } finally {
        if (pending === controller) pending = undefined;
      }
    }
    function replace() {
      pending?.abort();
      pending = undefined;
      clear();
      void restore();
    }
    function check() {
      if (!document.hidden && active.current?.session_id) void restore();
    }
    function resume(event: PageTransitionEvent) {
      if (event.persisted) replace();
    }
    const timer = setInterval(check, 60000);
    if (bus) bus.onmessage = replace;
    window.addEventListener("offline", suspend);
    window.addEventListener("online", restore);
    window.addEventListener("pageshow", resume);
    document.addEventListener("visibilitychange", check);
    void restore();
    return () => {
      generation.current++;
      pending?.abort();
      clearInterval(timer);
      bus?.close();
      channel.current = null;
      window.removeEventListener("offline", suspend);
      window.removeEventListener("online", restore);
      window.removeEventListener("pageshow", resume);
      document.removeEventListener("visibilitychange", check);
    };
  }, [ready, access.mode]);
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
    if (!navigator.onLine) return;
    const first = active.current !== who;
    if (!first && busy) return;
    if (first) generation.current++;
    active.current = who;
    setAuth(who);
    if (first) setCloud(null);
    setBusy(true);
    say("");
    syncStatusText("正在读取云端自选…");
    try {
      let values = await watchlist(who);
      if (active.current !== who) return;
      if (move && guest?.length) {
        const remote = new Set(values);
        const missing = guest.filter((code) => !remote.has(code));
        // At most two writes in flight. Drain each pair before reporting a partial failure.
        for (let offset = 0; offset < missing.length; offset += 2) {
          if (active.current !== who) return;
          syncStatusText(
            `正在移入自选，已提交 ${offset} / ${missing.length} 只`,
          );
          const results = await Promise.allSettled(
            missing
              .slice(offset, offset + 2)
              .map((code) => changeWatch(who, code, false)),
          );
          const failed =
            results.find(
              (r) =>
                r.status === "rejected" &&
                r.reason instanceof Failure &&
                r.reason.status === 401,
            ) ?? results.find((r) => r.status === "rejected");
          if (failed?.status === "rejected") throw failed.reason;
        }
        if (active.current !== who) return;
        syncStatusText("正在核对云端自选…");
        values = await watchlist(who);
        if (active.current !== who) return;
        const current = localCodes();
        const confirmed = new Set(values),
          original = new Set(guest);
        if (!current || guest.some((c) => !confirmed.has(c)))
          throw new Failure(502);
        const keep = current.filter((c) => !original.has(c));
        save(keep);
        setGuest(keep);
        syncStatusText(
          `已核对 ${guest.length} 只本机自选，新增 ${missing.length} 只。`,
        );
      } else syncStatusText(first ? "" : "已同步云端自选");
      setCloud(values);
    } catch (e) {
      if (active.current !== who) return;
      fail(e, who);
      if (active.current === who) {
        const detail = move
          ? "本机副本已保留。请在用户中心重新移入，已同步的自选会自动跳过。"
          : "请重新同步云端自选。";
        syncStatusText(message(e) + detail);
        say(message(e) + detail);
        if (move) setCloud(null);
      }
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
    syncStatusText("");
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
      say("未确认退出，联网后请核对会话并重新退出。");
    } finally {
      clear();
      if (auth?.session_id) announce();
    }
  }
  return {
    access,
    checking,
    announce,
    clear,
    auth,
    guest,
    syncStatus,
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
const loadProfile = () => import("./profile");
const loadRules = () => import("./rules");
function usePanel<T>(enabled: boolean, loader: () => Promise<T>) {
  const [panel, setPanel] = useState<T>(),
    [failed, setFailed] = useState(false),
    [attempt, retry] = useState(0);
  useEffect(() => {
    if (!enabled) return;
    let stopped = false;
    setFailed(false);
    loader()
      .then((value) => {
        if (!stopped) setPanel(value);
      })
      .catch(() => {
        if (!stopped) setFailed(true);
      });
    return () => {
      stopped = true;
    };
  }, [enabled, loader, attempt]);
  return { panel, failed, retry: () => retry((n) => n + 1) };
}
function Sync({ account }: { account: Account }) {
  const [confirm, ask] = useState(false);
  const auth = account.auth!;
  return (
    <section aria-label="自选同步">
      <div className="line">
        <strong>云端自选 · {account.codes?.length ?? "—"} 只</strong>
        <button disabled={account.busy} onClick={() => void account.load(auth)}>
          重新同步
        </button>
      </div>
      {!!account.guest?.length &&
        (confirm ? (
          <>
            <p>
              将本机 {account.guest.length} 只自选移入 {auth.user.email}
              。核对成功后清除这些本机副本。
            </p>
            <div className="line">
              <button
                disabled={account.busy}
                onClick={() => {
                  ask(false);
                  void account.load(auth, true);
                }}
              >
                确认移入
              </button>
              <button onClick={() => ask(false)}>取消</button>
            </div>
          </>
        ) : (
          <button disabled={account.busy} onClick={() => ask(true)}>
            移入本机自选（{account.guest.length}）
          </button>
        ))}
      <p role="status">{account.syncStatus}</p>
    </section>
  );
}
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
  const extra = usePanel(account.access.mode === "accounts", loadProfile);
  const rules = usePanel(account.access.rules, loadRules);
  function finish(notice: string) {
    account.clear();
    account.announce();
    account.say(notice);
    close();
  }
  const [prefs, setPrefs] = useState<Settings>(),
    [status, set] = useState(""),
    [attempt, retry] = useState(0),
    [busy, wait] = useState(false);
  useEffect(() => {
    const c = new AbortController();
    set("正在加载偏好…");
    request("settings", { auth, signal: c.signal })
      .then((r) => {
        if (!c.signal.aborted) {
          setPrefs(settings.parse(r.data));
          set("");
        }
      })
      .catch((e) => {
        if (!c.signal.aborted) {
          set(message(e));
          if (e instanceof Failure && e.status === 401) account.fail(e, auth);
        }
      });
    return () => c.abort();
  }, [auth, attempt]);
  async function submit(e: FormEvent) {
    e.preventDefault();
    if (busy || !prefs) return;
    wait(true);
    set("正在保存偏好…");
    try {
      const saved = settings.parse(
        (await request("settings", { method: "PUT", auth, body: prefs })).data,
      );
      setPrefs(saved);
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
      <Sync key={account.guest?.join()} account={account} />
      <p className="muted">
        {auth.session_id ? "会话有效期内可刷新恢复" : "刷新页面后需重新登录"}
      </p>
      {account.access.rules ? (
        rules.panel ? (
          <rules.panel.Rules auth={auth} fail={account.fail} />
        ) : rules.failed ? (
          <button onClick={rules.retry}>重新加载提醒与公式</button>
        ) : (
          <p role="status">正在加载提醒与公式…</p>
        )
      ) : (
        <p className="muted">提醒与公式管理暂未开放。</p>
      )}
      {auth.user.role === "admin" && !account.access.management && (
        <p>当前站点未开放账号管理。</p>
      )}
      {auth.user.role === "admin" &&
        account.access.management &&
        extra.panel && (
          <extra.panel.Management
            auth={auth}
            finish={finish}
            fail={account.fail}
          />
        )}
      {account.access.mode === "accounts" ? (
        <>
          {extra.panel ? (
            <extra.panel.Identity
              auth={auth}
              avatars={account.access.avatars}
              fail={account.fail}
            />
          ) : extra.failed ? (
            <button onClick={extra.retry}>重新加载个人资料</button>
          ) : (
            <p role="status">正在加载个人资料…</p>
          )}
          <ChangePassword auth={auth} finish={finish} />
        </>
      ) : (
        <p>
          当前提供基础账号服务。昵称、头像、改密和自助注销暂未开放，可管理自选和显示偏好。
        </p>
      )}
      {prefs && (
        <form
          aria-label="显示偏好"
          aria-busy={busy}
          onSubmit={submit}
          onChange={() => set("")}
        >
          <h3>显示偏好</h3>
          <label>
            登录后默认板块
            <select
              disabled={busy}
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
              disabled={busy}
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
            显示模式
            <select
              disabled={busy}
              value={prefs.dark_mode}
              onChange={(e) =>
                setPrefs({
                  ...prefs,
                  dark_mode: e.target.value as Settings["dark_mode"],
                })
              }
            >
              <option value="auto">跟随系统</option>
              <option value="light">浅色模式</option>
              <option value="dark">深色模式</option>
            </select>
          </label>
          <label>
            <input
              type="checkbox"
              disabled={busy}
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
      {!prefs && status && status !== "正在加载偏好…" && (
        <button onClick={() => retry((n) => n + 1)}>重新加载偏好</button>
      )}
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
      {account.access.mode === "accounts" &&
        auth.user.role !== "admin" &&
        extra.panel && <extra.panel.Closure auth={auth} finish={finish} />}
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
  const allowed = (m: keyof typeof modes) =>
    m === "login"
      ? account.access.mode !== "off"
      : m === "register" || m === "verify"
        ? account.access.registration
        : account.access.recovery;
  const emailDraft = useRef("");
  const formRef = useRef<HTMLFormElement>(null);
  const [visible, showPassword] = useState(false);
  useEffect(() => {
    showPassword(false);
    const field = formRef.current?.querySelector<HTMLInputElement>("input");
    if (field && !matchMedia("(pointer: coarse)").matches) field.focus();
  }, [mode, account.checking]);
  const signing = mode === "register" || mode === "login";
  async function submit(e: FormEvent<HTMLFormElement>) {
    e.preventDefault();
    if (busy || !allowed(mode)) return;
    const node = e.currentTarget;
    const form = new FormData(node),
      email = String(form.get("email")).trim(),
      password = String(form.get("password") ?? "");
    if (form.has("email")) emailDraft.current = email;
    if (mode !== "login" && mode !== "recover" && [...password].length < 12) {
      set("密码至少需要 12 个字符");
      node.querySelector<HTMLInputElement>("[name=password]")?.focus();
      return;
    }
    wait(true);
    showPassword(false);
    set("");
    try {
      const { data } = await request("auth/" + mode, {
        method: "POST",
        body:
          mode === "recover"
            ? { email }
            : mode === "reset" || mode === "verify"
              ? { token: String(form.get("token")).trim(), password }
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
        set(
          "已登记验证请求，未确认邮件投递。收到验证码后，请在签发后 15 分钟内设置密码。",
        );
      } else if (mode === "verify" && !session.safeParse(data).success) {
        z.object({ verified: z.literal(true) }).parse(data);
        change("login");
        set("验证通过，请登录");
      } else if (signing || mode === "verify") {
        const who = session.parse(data);
        if (
          who.token &&
          !["127.0.0.1", "localhost", "[::1]"].includes(location.hostname)
        )
          throw new Failure(502);
        if (who.session_id) account.announce();
        void account.load(who, form.has("move"));
        close();
      } else if (mode === "recover") {
        z.object({ accepted: z.literal(true) }).parse(data);
        change("reset");
        set(
          "请求已受理，不确认账号是否存在或邮件已送达。若收到重置码，请在签发后 15 分钟内使用。",
        );
      } else {
        z.object({ reset: z.literal(true) }).parse(data);
        account.announce();
        change("login");
        set("密码已更新，请重新登录");
      }
    } catch (e) {
      if (e instanceof Failure && e.status === 401) {
        const field = node.querySelector<HTMLInputElement>(
          mode === "login" ? "[name=password]" : "[name=token]",
        );
        field?.select();
      }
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
      {account.checking ? (
        <p role="status">正在确认账号服务…</p>
      ) : !allowed(mode) ? (
        <p role="status">{modes[mode]}暂未开放，可继续以游客身份查询行情。</p>
      ) : (
        <form key={mode} ref={formRef} aria-busy={busy} onSubmit={submit}>
          {mode !== "reset" && mode !== "verify" ? (
            <label>
              邮箱
              <input
                required
                name="email"
                readOnly={busy}
                defaultValue={emailDraft.current}
                spellCheck={false}
                autoCapitalize="none"
                inputMode="email"
                type="email"
                autoComplete="username"
                onChange={(e) => {
                  emailDraft.current = e.currentTarget.value;
                  const move = e.currentTarget.form?.elements.namedItem("move");
                  if (move instanceof HTMLInputElement) move.checked = false;
                }}
              />
            </label>
          ) : (
            <label>
              {mode === "verify" ? "邮箱验证码" : "重置码"}
              <input
                required
                type="password"
                name="token"
                readOnly={busy}
                autoCapitalize="none"
                autoComplete="one-time-code"
                spellCheck={false}
                pattern={String.raw`.*\S.*`}
                title="请粘贴邮件中的验证码"
              />
            </label>
          )}
          {mode !== "recover" && (
            <label>
              {mode === "reset" || mode === "verify" ? "新密码" : "密码"}
              <input
                required
                name="password"
                type={visible ? "text" : "password"}
                readOnly={busy}
                autoCapitalize="none"
                spellCheck={false}
                enterKeyHint="go"
                minLength={mode === "login" ? 1 : 12}
                maxLength={128}
                placeholder={
                  mode === "login" ? "请输入密码" : "12 至 128 个字符"
                }
                autoComplete={
                  mode === "login" ? "current-password" : "new-password"
                }
              />
            </label>
          )}
          {mode !== "recover" && (
            <button
              type="button"
              disabled={busy}
              aria-pressed={visible}
              onClick={() => showPassword(!visible)}
            >
              {visible ? "隐藏密码" : "显示密码"}
            </button>
          )}
          {mode === "login" && !!account.guest?.length && (
            <label>
              <input
                disabled={busy}
                name="move"
                key={account.guest.join()}
                type="checkbox"
              />{" "}
              将本机 {account.guest.length}{" "}
              只自选移入此账号，核对成功后清除本机副本
            </label>
          )}
          {mode === "recover" && (
            <p>找回密码需要已开通的邮件服务。提交后请勿向他人透露重置码。</p>
          )}
          {mode === "register" && (
            <p>
              注册开放情况以服务端为准。邮箱验证注册时，本次密码只做长度检查，实际密码在验证时设置。
            </p>
          )}
          {mode === "register" && (
            <label>
              <input required type="checkbox" /> 我已阅读并同意 {terms}
            </label>
          )}
          <p role="status" aria-atomic="true">
            {status}
          </p>
          <button className="primary" disabled={busy}>
            {busy ? "处理中…" : modes[mode]}
          </button>
        </form>
      )}
      {mode === "login" &&
        allowed(mode) &&
        (!account.access.registration || !account.access.recovery) && (
          <p className="muted">
            {[
              !account.access.registration && "注册与邮箱验证",
              !account.access.recovery && "密码找回",
            ]
              .filter(Boolean)
              .join("、")}
            暂未开放。
          </p>
        )}
      <div className="line">
        {(Object.keys(modes) as (keyof typeof modes)[])
          .filter((m) =>
            mode === "login"
              ? m === "register" || m === "recover"
              : mode === "register"
                ? m === "login" || m === "verify"
                : mode === "recover"
                  ? m === "login" || m === "reset"
                  : m === "login" ||
                    (mode === "verify" ? m === "register" : m === "recover"),
          )
          .filter(allowed)
          .map((m) => (
            <button
              key={m}
              disabled={busy}
              onClick={() => {
                set("");
                change(m);
              }}
            >
              {mode === "verify" && m === "register"
                ? "重新申请验证码"
                : mode === "reset" && m === "recover"
                  ? "重新申请重置码"
                  : modes[m]}
            </button>
          ))}
      </div>
    </Modal>
  );
}

function ChangePassword({
  auth,
  finish,
}: {
  auth: Session;
  finish: (s: string) => void;
}) {
  const [status, say] = useState(""),
    [busy, wait] = useState(false);
  return (
    <details
      onToggle={(e) => {
        if (!e.currentTarget.open)
          e.currentTarget.querySelector("form")?.reset();
      }}
    >
      <summary>修改密码</summary>
      <form
        onSubmit={async (e) => {
          e.preventDefault();
          const form = e.currentTarget,
            fields = new FormData(form);
          if (busy) return;
          if (fields.get("password") !== fields.get("repeat")) {
            form.querySelector<HTMLInputElement>("[name=repeat]")?.select();
            say("新密码输入不一致");
            return;
          }
          wait(true);
          say("正在修改密码…");
          try {
            const result = await request("auth/password", {
              auth,
              method: "POST",
              body: {
                current_password: fields.get("old"),
                password: fields.get("password"),
              },
            });
            z.object({ changed: z.literal(true) }).parse(result.data);
            finish("密码已修改，所有会话已撤销，请重新登录");
          } catch (e) {
            say(
              e instanceof Failure && e.status === 401
                ? "原密码错误或会话已失效"
                : e instanceof Failure && e.status === 404
                  ? "当前服务未开通修改密码"
                  : message(e),
            );
          } finally {
            form.reset();
            wait(false);
          }
        }}
      >
        <p>新密码须为 12 至 128 个字符。成功后需要在所有设备重新登录。</p>
        <label>
          原密码
          <input
            type="password"
            name="old"
            readOnly={busy}
            autoComplete="current-password"
            required
          />
        </label>
        <label>
          新密码
          <input
            type="password"
            name="password"
            readOnly={busy}
            autoComplete="new-password"
            minLength={12}
            maxLength={128}
            required
          />
        </label>
        <label>
          确认新密码
          <input
            type="password"
            name="repeat"
            readOnly={busy}
            autoComplete="new-password"
            minLength={12}
            maxLength={128}
            required
          />
        </label>
        <p role="status">{status}</p>
        <button disabled={busy}>确认修改密码</button>
      </form>
    </details>
  );
}
