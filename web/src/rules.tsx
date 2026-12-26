import { useState, useEffect, type FormEvent } from "react";
import { z } from "zod";
import { Failure, message, request, type Session } from "./api";
import { time } from "./detail";
const kinds = {
  alerts: "行情提醒",
  formulas: "公式管理",
  "formulas/groups": "公式分组",
};
type Kind = keyof typeof kinds;
const fields = {
  premium_rate: "折溢价率 (%)",
  change_pct: "涨跌幅 (%)",
  amount: "成交额 (元)",
  close: "场内价 (元)",
  nav: "净值",
};
const row = z.object({
  id: z.union([
    z.number().int().positive(),
    z.string().regex(/^[a-zA-Z0-9-]+$/),
  ]),
  name: z.string(),
  group_id: z.number().nullish(),
  version: z.number().int().optional(),
  description: z.string().nullish(),
  expression: z.string().optional(),
  fund_code: z.string().nullish(),
  last_triggered_at: z.string().nullish(),
  is_active: z.boolean().optional(),
  condition: z
    .object({
      op: z.string(),
      conditions: z.array(
        z.object({ field: z.string(), op: z.string(), value: z.number() }),
      ),
    })
    .optional(),
});
type Rule = z.infer<typeof row>;
type Props = { auth: Session; fail: (e: unknown, s: Session) => void };
export function Rules(props: Props) {
  const [tab, set] = useState<Kind>();
  return (
    <>
      <div className="line">
        {(Object.keys(kinds) as Kind[]).map((k) => (
          <button
            key={k}
            aria-pressed={tab === k}
            onClick={() => set(tab === k ? undefined : k)}
          >
            {kinds[k]}
          </button>
        ))}
      </div>
      {tab && <Manager key={tab} kind={tab} {...props} />}
    </>
  );
}
function Manager({ auth, fail, kind }: Props & { kind: Kind }) {
  const [items, list] = useState<Rule[]>(),
    [target, edit] = useState<Rule>(),
    [pending, remove] = useState<Rule>(),
    [error, say] = useState(""),
    [busy, wait] = useState(false),
    [tick, reload] = useState(0);
  const [groups, setGroups] = useState<Rule[]>();
  const alert = kind === "alerts",
    formula = kind === "formulas";
  function report(e: unknown) {
    say(
      e instanceof Failure && [404, 503].includes(e.status)
        ? kinds[kind] + "暂不可用"
        : e instanceof Failure && e.status === 409
          ? "内容已更新，请重新加载后编辑"
          : message(e),
    );
    if (e instanceof Failure && e.status === 401) fail(e, auth);
  }
  useEffect(() => {
    const c = new AbortController();
    wait(true);
    say("");
    if (formula)
      request("formulas/groups", { auth, signal: c.signal })
        .then((r) => {
          if (!c.signal.aborted) setGroups(row.array().parse(r.data));
        })
        .catch((e) => {
          if (!c.signal.aborted) report(e);
        });
    request(kind, { auth, signal: c.signal })
      .then((r) => {
        if (!c.signal.aborted) list(row.array().parse(r.data));
      })
      .catch((e) => {
        if (!c.signal.aborted) report(e);
      })
      .finally(() => {
        if (!c.signal.aborted) wait(false);
      });
    return () => c.abort();
  }, [kind, tick, auth]);
  async function change(
    path: string,
    method: "POST" | "PUT" | "DELETE",
    body?: object,
  ) {
    wait(true);
    say("");
    try {
      const { data } = await request(path, { auth, body, method });
      if (method === "DELETE")
        z.object({ deleted: z.literal(true) }).parse(data);
      else row.parse(data);
      edit(undefined);
      remove(undefined);
      list(undefined);
      reload((t) => t + 1);
    } catch (e) {
      report(e);
      wait(false);
    }
  }
  function submit(e: FormEvent<HTMLFormElement>) {
    e.preventDefault();
    const f = new FormData(e.currentTarget);
    const name = String(f.get("name")).trim();
    if (!name) return say("请填写名称");
    const body = alert
      ? {
          name,
          fund_code: f.get("code") || null,
          condition: {
            op: "and",
            conditions: [
              {
                field: f.get("field"),
                op: f.get("op"),
                value: Number(f.get("value")),
              },
            ],
          },
        }
      : {
          name,
          description: f.get("description"),
          ...(formula && {
            expression: f.get("expression"),
            ...(groups && {
              group_id: f.get("group") ? Number(f.get("group")) : null,
            }),
          }),
        };
    void change(
      target
        ? kind + "/" + target.id + (formula ? "?version=" + target.version : "")
        : kind,
      target ? "PUT" : "POST",
      body,
    );
  }
  return (
    <div className="rules">
      <h3>{kinds[kind]}</h3>
      <p role="status">{error || (busy ? "处理中…" : "")}</p>
      {error && (
        <button
          disabled={busy}
          onClick={() => {
            edit(undefined);
            reload((t) => t + 1);
          }}
        >
          重新加载
        </button>
      )}
      {items && (
        <>
          {alert && (
            <small>提醒以服务端记录为准，保存规则不代表邮件已开通。</small>
          )}
          {!items.length && <p>暂无记录</p>}
          {items.map((item) => (
            <div className="rule" key={item.id}>
              <b>{item.name}</b>
              {alert ? (
                <>
                  <p>
                    {item.fund_code || "全部基金"} ·{" "}
                    {item.is_active ? "已开启" : "已暂停"}
                  </p>
                  {item.condition?.conditions.map((term, i) => (
                    <p key={i}>
                      {Object.hasOwn(fields, term.field)
                        ? fields[term.field as keyof typeof fields]
                        : term.field}{" "}
                      {term.op} {term.value}
                    </p>
                  ))}
                  {item.last_triggered_at && (
                    <small>上次触发 {time(item.last_triggered_at)}</small>
                  )}
                  <button
                    disabled={busy}
                    onClick={() =>
                      void change(kind + "/" + item.id + "/toggle", "PUT", {
                        is_active: !item.is_active,
                      })
                    }
                  >
                    {item.is_active ? "暂停" : "开启"}
                  </button>
                </>
              ) : (
                <>
                  <p>{item.expression}</p>
                  {item.group_id != null && (
                    <small>
                      {groups?.find((g) => g.id === item.group_id)?.name}
                    </small>
                  )}
                  <small>{item.description}</small>
                  <button
                    disabled={busy || (formula && item.version == null)}
                    onClick={() => edit(item)}
                  >
                    编辑
                  </button>
                </>
              )}
              {pending === item ? (
                <>
                  <button
                    disabled={busy}
                    onClick={() => void change(kind + "/" + item.id, "DELETE")}
                  >
                    确认删除
                  </button>
                  <button onClick={() => remove(undefined)}>取消</button>
                </>
              ) : (
                <button disabled={busy} onClick={() => remove(item)}>
                  删除
                </button>
              )}
            </div>
          ))}
          <form key={target?.id ?? "new"} onSubmit={submit}>
            <label>
              名称
              <input
                required
                name="name"
                maxLength={80}
                defaultValue={target?.name}
              />
            </label>
            {alert ? (
              <>
                <label>
                  基金代码
                  <input
                    name="code"
                    inputMode="numeric"
                    pattern="[0-9]{6}"
                    placeholder="六位代码，留空为全部"
                  />
                </label>
                <label>
                  指标
                  <select name="field">
                    {Object.entries(fields).map(([k, v]) => (
                      <option key={k} value={k}>
                        {v}
                      </option>
                    ))}
                  </select>
                </label>
                <label>
                  条件
                  <select name="op">
                    {[">", "<", ">=", "<="].map((op) => (
                      <option key={op}>{op}</option>
                    ))}
                  </select>
                </label>
                <label>
                  阈值
                  <input name="value" type="number" step="any" required />
                </label>
              </>
            ) : (
              <>
                {formula && groups && (
                  <label>
                    所属分组
                    <select name="group" defaultValue={target?.group_id ?? ""}>
                      <option value="">不分组</option>
                      {groups.map((g) => (
                        <option value={g.id} key={g.id}>
                          {g.name}
                        </option>
                      ))}
                    </select>
                  </label>
                )}
                {formula && (
                  <small>
                    最多 10 条。可使用 close、nav、premium_rate 等字段，例如
                    close - nav。
                  </small>
                )}
                {formula && (
                  <label>
                    表达式
                    <input
                      name="expression"
                      required
                      defaultValue={target?.expression}
                    />
                  </label>
                )}
                <label>
                  说明
                  <input
                    name="description"
                    defaultValue={target?.description ?? ""}
                  />
                </label>
              </>
            )}
            <button disabled={busy} className="primary">
              {target
                ? "保存更改"
                : "新增" + (alert ? "提醒" : formula ? "公式" : "分组")}
            </button>
            {target && (
              <button type="button" onClick={() => edit(undefined)}>
                取消编辑
              </button>
            )}
          </form>
        </>
      )}
    </div>
  );
}
