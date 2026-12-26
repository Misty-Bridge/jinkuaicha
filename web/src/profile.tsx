import { useEffect, useState } from "react";
import { z } from "zod";
import {
  credentialsFor,
  base,
  Failure,
  message,
  request,
  type Session,
} from "./api";
const profile = z.object({
  id: z.string(),
  nickname: z.string(),
  has_avatar: z.boolean(),
});
async function avatar(auth: Session, signal: AbortSignal, file?: File) {
  const response = await fetch(base + "auth/avatar", {
    headers: credentialsFor(auth),
    method: file ? "PUT" : "GET",
    body: file,
    signal: AbortSignal.any([signal, AbortSignal.timeout(15000)]),
    redirect: "error",
    cache: "no-store",
    mode: "same-origin",
    credentials: auth.session_id ? "same-origin" : "omit",
  });
  if (!response.ok) throw new Failure(response.status);
  if (file) {
    z.object({
      code: z.literal(0),
      data: z.object({ has_avatar: z.literal(true) }),
    }).parse(await response.json());
    return;
  }
  if (response.headers.get("content-type") !== "image/png")
    throw new Failure(502);
  return response.blob();
}
export function Identity({
  auth,
  avatars,
  fail,
}: {
  auth: Session;
  avatars: boolean;
  fail: (e: unknown, s: Session) => void;
}) {
  const [name, set] = useState(auth.user.nickname ?? ""),
    [image, show] = useState<Blob>(),
    [url, link] = useState(""),
    [status, say] = useState(""),
    [busy, wait] = useState(true);
  function error(e: unknown) {
    say(message(e));
    if (e instanceof Failure && e.status === 401) fail(e, auth);
  }
  useEffect(() => {
    const c = new AbortController();
    request("auth/me", { auth, signal: c.signal })
      .then(async (r) => {
        const user = profile.parse(r.data);
        if (user.id !== auth.user.id) throw new Failure(401);
        set(user.nickname);
        if (avatars && user.has_avatar) show(await avatar(auth, c.signal));
      })
      .catch((e) => {
        if (!c.signal.aborted) error(e);
      })
      .finally(() => wait(false));
    return () => c.abort();
  }, [auth, avatars]);
  useEffect(() => {
    if (!image) return;
    const src = URL.createObjectURL(image);
    link(src);
    return () => URL.revokeObjectURL(src);
  }, [image]);
  async function upload(file: File) {
    if (file.size > 32768 || file.type !== "image/png") {
      say("请选择不超过 32 KiB 的 PNG 图片");
      return;
    }
    wait(true);
    try {
      await avatar(auth, new AbortController().signal, file);
      show(file);
      say("头像已更新");
    } catch (e) {
      error(e);
    } finally {
      wait(false);
    }
  }
  return (
    <details open>
      <summary>个人资料</summary>
      {url && <img width={48} height={48} src={url} alt="我的头像" />}
      <form
        onSubmit={async (e) => {
          e.preventDefault();
          wait(true);
          try {
            const updated = profile.parse(
              (
                await request("auth/me", {
                  method: "PATCH",
                  auth,
                  body: { nickname: name },
                })
              ).data,
            );
            set(updated.nickname);
            say("昵称已保存");
          } catch (e) {
            error(e);
          } finally {
            wait(false);
          }
        }}
      >
        <label>
          昵称
          <input
            maxLength={32}
            value={name}
            onChange={(e) => set(e.target.value)}
          />
        </label>
        <button disabled={busy}>保存昵称</button>
      </form>
      {avatars ? (
        <label>
          头像 · PNG，最大 32 KiB，512 × 512
          <input
            type="file"
            accept="image/png"
            disabled={busy}
            onChange={(e) => {
              const file = e.target.files?.[0];
              if (file) void upload(file);
              e.target.value = "";
            }}
          />
        </label>
      ) : (
        <p>头像服务暂未开放。</p>
      )}
      <p role="status">{status}</p>
    </details>
  );
}

const person = z.object({
  id: z.string().uuid(),
  role: z.string(),
  state: z.string(),
  nickname: z.string().nullish(),
});
const actions = {
  ban: "封禁",
  unban: "解除封禁",
  promote: "设为管理员",
  demote: "取消管理员",
  revoke: "撤销会话",
};
type Person = z.infer<typeof person>;
type AdminAction = keyof typeof actions;
export function Management({
  auth,
  finish,
  fail,
}: {
  auth: Session;
  finish: (notice: string) => void;
  fail: (e: unknown, a: Session) => void;
}) {
  const [page, set] = useState<Person[]>([]),
    [after, cursor] = useState<string[]>([]),
    [busy, wait] = useState(false),
    [status, say] = useState("");
  const [chosen, choose] = useState<{ person: Person; action: AdminAction }>();
  const [metric, report] = useState("");
  async function monitor() {
    wait(true);
    report("");
    try {
      const { data } = await request("admin/monitor", { auth });
      const { database } = z
        .object({
          database: z.object({
            connections: z.number().int().nonnegative(),
            idle: z.number().int().nonnegative(),
          }),
        })
        .parse(data);
      report("数据库连接 " + database.connections + "，空闲 " + database.idle);
    } catch (e) {
      report(
        e instanceof Failure && [403, 401].includes(e.status)
          ? "当前无权查看监控"
          : "监控暂不可用",
      );
      if (e instanceof Failure && e.status === 401) fail(e, auth);
    } finally {
      wait(false);
    }
  }
  async function load(stack: string[]) {
    wait(true);
    say("");
    choose(undefined);
    try {
      const result = await request(
        "admin/users" + (stack.length ? "?after=" + stack.at(-1) : ""),
        { auth },
      );
      set(person.array().parse(result.data));
      cursor(stack);
    } catch (e) {
      set([]);
      say(message(e));
      if (e instanceof Failure && e.status === 401) fail(e, auth);
    } finally {
      wait(false);
    }
  }
  return (
    <details
      onToggle={(e) => {
        if (e.currentTarget.open) void load([]);
        else choose(undefined);
      }}
    >
      <summary>账号管理</summary>
      {auth.session_id && (
        <p>当前仅开放账号目录和连接状态查询，管理写操作尚未开放。</p>
      )}
      <button disabled={busy} onClick={monitor}>
        查询连接状态
      </button>
      <p role="status">{metric}</p>
      {!chosen &&
        page.map((p) => (
          <div className="rule" key={p.id}>
            <p>
              {p.nickname || "未设置昵称"} ·{" "}
              {p.role === "admin" ? "管理员" : "用户"} ·{" "}
              {(
                {
                  active: "正常",
                  closed: "已注销",
                  banned: "已封禁",
                  pending: "待验证",
                } as Record<string, string>
              )[p.state] ?? p.state}
            </p>
            <small>{p.id}</small>
            {!auth.session_id && p.state !== "closed" && (
              <div>
                {(Object.keys(actions) as AdminAction[])
                  .filter((k) => {
                    if (k === "revoke") return true;
                    if (p.id === auth.user.id) return false;
                    return k === "ban"
                      ? p.state !== "banned"
                      : k === "unban"
                        ? p.state === "banned"
                        : k === "promote"
                          ? p.role !== "admin" && p.state === "active"
                          : p.role === "admin";
                  })
                  .map((action) => (
                    <button
                      key={action}
                      disabled={busy}
                      onClick={() => {
                        choose({ person: p, action });
                        say("");
                      }}
                    >
                      {actions[action]}
                    </button>
                  ))}
              </div>
            )}
          </div>
        ))}
      {chosen ? (
        <form
          onSubmit={async (e) => {
            e.preventDefault();
            const form = e.currentTarget;
            wait(true);
            const id = chosen.person.id;
            try {
              const response = await request("admin/users/" + id, {
                method: "POST",
                auth,
                body: {
                  action: chosen.action,
                  current_password: new FormData(form).get("password"),
                },
              });
              z.object({ id: z.literal(id), revoked: z.literal(true) }).parse(
                response.data,
              );
              if (auth.user.id === id) {
                finish("已撤销本账号所有会话");
                return;
              }
              await load(after);
            } catch (e) {
              say(
                e instanceof Failure && e.status === 401
                  ? "身份校验失败，请检查密码或重新登录"
                  : message(e),
              );
            } finally {
              form.reset();
              wait(false);
            }
          }}
        >
          <p>
            您将对 {chosen.person.nickname || "此用户"}（{chosen.person.id}
            ）执行“{actions[chosen.action]}”。该账号的所有会话都会被撤销。
          </p>
          <label>
            管理员当前密码
            <input
              name="password"
              type="password"
              autoComplete="current-password"
              required
            />
          </label>
          <button disabled={busy}>确认操作</button>
          <button
            type="button"
            disabled={busy}
            onClick={() => choose(undefined)}
          >
            取消
          </button>
        </form>
      ) : (
        <div className="line">
          <button
            disabled={busy || !after.length}
            onClick={() => void load(after.slice(0, -1))}
          >
            上一组
          </button>
          <button
            disabled={busy || page.length < 50}
            onClick={() => void load([...after, page.at(-1)!.id])}
          >
            下一组
          </button>
        </div>
      )}
      <p role="status">{busy ? "处理中…" : status}</p>
    </details>
  );
}
export function Closure({
  auth,
  finish,
}: {
  auth: Session;
  finish: (notice: string) => void;
}) {
  const [busy, wait] = useState(false),
    [status, say] = useState("");
  return (
    <details
      onToggle={(e) => {
        if (!e.currentTarget.open)
          e.currentTarget.querySelector("form")?.reset();
      }}
    >
      <summary>注销账号</summary>
      <form
        onSubmit={async (e) => {
          e.preventDefault();
          const form = e.currentTarget;
          wait(true);
          say("");
          try {
            const response = await request("auth/close", {
              method: "POST",
              auth,
              body: {
                confirm: true,
                current_password: new FormData(form).get("password"),
              },
            });
            z.object({
              closed: z.literal(true),
              cleanup_pending: z.boolean(),
            }).parse(response.data);
            finish("账号已注销，历史资料清理状态请联系运营方确认。");
          } catch (e) {
            say(
              e instanceof Failure && e.status === 401
                ? "身份校验失败，请检查密码或重新登录"
                : e instanceof Failure && e.status === 404
                  ? "当前服务未开通自助注销"
                  : message(e),
            );
          } finally {
            form.reset();
            wait(false);
          }
        }}
      >
        <p>
          注销将撤销会话并停止账号访问。原邮箱无法重新注册，历史记录不会立即全部删除。
        </p>
        <label>
          当前密码
          <input
            type="password"
            name="password"
            autoComplete="current-password"
            required
          />
        </label>
        <label>
          <input type="checkbox" required />{" "}
          我理解上述后果，确认永久注销当前账号
        </label>
        <button disabled={busy}>确认注销</button>
        <p role="status">{status}</p>
      </form>
    </details>
  );
}
