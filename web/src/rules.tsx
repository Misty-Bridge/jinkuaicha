import { useState, useEffect, useRef, type FormEvent } from "react";
import { z } from "zod";
import { Failure, message, request, time, type Session } from "./api";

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
      <div className="line" role="group" aria-label="提醒与公式">
        {(Object.keys(kinds) as Kind[]).map((k) => (
          <button
            key={k}
            aria-pressed={tab === k}
            aria-expanded={tab === k}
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
  const [notice, notify] = useState("");
  const [fieldError, invalid] = useState("");
  const editor = useRef<HTMLFormElement>(null);
  const heading = useRef<HTMLHeadingElement>(null);
  const confirm = useRef<HTMLButtonElement>(null);
  useEffect(() => {
    if (target) editor.current?.querySelector("input")?.focus();
  }, [target]);
  useEffect(() => {
    if (pending) confirm.current?.focus();
  }, [pending]);
  const alert = kind === "alerts",
    formula = kind === "formulas";
  function report(e: unknown) {
    say(
      e instanceof Failure && [404, 503].includes(e.status)
        ? kinds[kind] + "暂不可用"
        : e instanceof Failure && e.status === 409
          ? "名称重复或内容已更新，请核对名称或重新加载后编辑"
          : message(e),
    );
    if (e instanceof Failure && e.status === 401) fail(e, auth);
  }
  useEffect(() => {
    const c = new AbortController();
    wait(true);
    say("");
    const read = async (path: string) =>
      row.array().parse((await request(path, { auth, signal: c.signal })).data);
    Promise.all([read(kind), formula ? read("formulas/groups") : undefined])
      .then(([rows, allGroups]) => {
        if (c.signal.aborted) return;
        list(rows);
        setGroups(allGroups);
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
    if (busy) return;
    wait(true);
    say("");
    notify("");
    try {
      const { data } = await request(path, { auth, body, method });
      if (method === "DELETE")
        z.object({ deleted: z.literal(true) }).parse(data);
      else row.parse(data);
      if (method === "DELETE") notify("已删除" + (pending?.name ?? ""));
      else if (path.endsWith("/toggle")) notify("提醒状态已更新");
      else {
        notify(method === "POST" ? "新增成功" : "更改已保存");
        editor.current?.reset();
        edit(undefined);
        invalid("");
      }
      remove(undefined);
      heading.current?.focus();
      reload((t) => t + 1);
    } catch (e) {
      report(e);
      wait(false);
    }
  }
  function submit(e: FormEvent<HTMLFormElement>) {
    e.preventDefault();
    if (busy) return;
    const form = e.currentTarget;
    function reject(field: string, text: string) {
      invalid(text);
      form.querySelector<HTMLInputElement>(`[name="${field}"]`)?.focus();
    }
    const f = new FormData(form);
    const name = String(f.get("name")).trim();
    if (!name) return reject("name", "请填写名称，不能只输入空格");
    const expression = String(f.get("expression") ?? "").trim();
    if (formula && !expression) return reject("expression", "请输入公式表达式");
    if (alert && !Number.isFinite(Number(f.get("value"))))
      return reject("value", "请输入有效阈值");
    invalid("");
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
            expression,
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
      <h3 tabIndex={-1} ref={heading}>
        {kinds[kind]}
      </h3>
      <p role="status" aria-atomic="true">
        {busy ? "处理中…" : error || notice}
      </p>
      {error && (
        <button
          disabled={busy}
          onClick={() => {
            edit(undefined);
            remove(undefined);
            notify("");
            invalid("");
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
          {!!items.length && (
            <button
              disabled={busy}
              onClick={() => {
                edit(undefined);
                invalid("");
                remove(undefined);
                requestAnimationFrame(() =>
                  editor.current?.querySelector("input")?.focus(),
                );
              }}
            >
              跳至新增表单
            </button>
          )}
          {items.map((item) => (
            <div
              className="rule"
              key={item.id}
              role="group"
              aria-label={item.name}
            >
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
                    disabled={busy || !!target || !!pending}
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
                    disabled={
                      busy || !!pending || (formula && item.version == null)
                    }
                    onClick={() => {
                      invalid("");
                      notify("");
                      edit(item);
                      editor.current?.querySelector("input")?.focus();
                    }}
                  >
                    编辑
                  </button>
                </>
              )}
              {pending === item ? (
                <>
                  <p>确定删除“{item.name}”吗？删除后无法恢复。</p>
                  <button
                    disabled={busy}
                    onClick={() => void change(kind + "/" + item.id, "DELETE")}
                  >
                    确认删除
                  </button>
                  <button
                    ref={confirm}
                    disabled={busy}
                    onClick={() => remove(undefined)}
                  >
                    取消
                  </button>
                </>
              ) : (
                <button
                  disabled={busy || !!target || !!pending}
                  onClick={() => remove(item)}
                >
                  删除
                </button>
              )}
            </div>
          ))}
          <form
            ref={editor}
            aria-busy={busy}
            key={target?.id ?? "new"}
            onSubmit={submit}
            onInput={() => invalid("")}
            onKeyDown={(e) => {
              if (
                e.key === "Escape" &&
                target &&
                !busy &&
                !e.nativeEvent.isComposing
              ) {
                e.preventDefault();
                e.stopPropagation();
                edit(undefined);
                invalid("");
                heading.current?.focus();
              }
            }}
          >
            <h4>
              {target
                ? "编辑 · " + target.name
                : "新增" + (alert ? "提醒" : formula ? "公式" : "分组")}
            </h4>
            <label>
              名称
              <input
                required
                name="name"
                readOnly={busy}
                enterKeyHint="next"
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
                    readOnly={busy}
                    maxLength={6}
                    title="请输入六位数字，留空表示全部基金"
                    inputMode="numeric"
                    pattern="[0-9]{6}"
                    placeholder="六位代码，留空为全部"
                  />
                </label>
                <label>
                  指标
                  <select name="field" disabled={busy}>
                    {Object.entries(fields).map(([k, v]) => (
                      <option key={k} value={k}>
                        {v}
                      </option>
                    ))}
                  </select>
                </label>
                <label>
                  条件
                  <select name="op" disabled={busy}>
                    {[">", "<", ">=", "<="].map((op) => (
                      <option key={op}>{op}</option>
                    ))}
                  </select>
                </label>
                <label>
                  阈值
                  <input
                    name="value"
                    readOnly={busy}
                    inputMode="decimal"
                    type="number"
                    step="any"
                    required
                    aria-describedby="threshold-hint"
                  />
                  <small id="threshold-hint">
                    百分比指标请直接填数值，如 2 表示 2%。
                  </small>
                </label>
              </>
            ) : (
              <>
                {formula && groups && (
                  <label>
                    所属分组
                    <select
                      disabled={busy}
                      name="group"
                      defaultValue={target?.group_id ?? ""}
                    >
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
                  <small id="formula-help">
                    最多 10 条。可使用 close、nav、premium_rate 等字段，例如
                    close - nav。
                  </small>
                )}
                {formula && (
                  <label>
                    表达式
                    <input
                      name="expression"
                      spellCheck={false}
                      readOnly={busy}
                      autoCapitalize="none"
                      aria-describedby="formula-help"
                      required
                      defaultValue={target?.expression}
                    />
                  </label>
                )}
                <label>
                  说明
                  <input
                    name="description"
                    readOnly={busy}
                    defaultValue={target?.description ?? ""}
                  />
                </label>
              </>
            )}
            <p role="status">{fieldError || error}</p>
            <button disabled={busy || !!pending} className="primary">
              {target
                ? "保存更改"
                : "新增" + (alert ? "提醒" : formula ? "公式" : "分组")}
            </button>
            {target && (
              <button
                type="button"
                disabled={busy}
                onClick={() => {
                  edit(undefined);
                  invalid("");
                  heading.current?.focus();
                }}
              >
                取消编辑
              </button>
            )}
          </form>
        </>
      )}
    </div>
  );
}
