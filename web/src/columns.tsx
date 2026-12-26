import { useState, useEffect, useRef } from "react";
import {
  ArrowUp,
  ArrowDown,
  GripVertical,
  LayoutList,
  Columns2,
  ChartNoAxesCombined,
  ListChecks,
} from "lucide-react";
import { z } from "zod";
import { Modal, settings, type Settings } from "./account";
import { publicMarket, request, message, type Session } from "./api";
export const labels = {
  close: "场内价",
  change_pct: "涨跌幅",
  nav: "净值",
  amount: "成交额",
  turnover_rate: "换手率",
  volume: "成交量（手）",
  avg_premium_3d: "三日均溢价",
  purchase_status: "申购状态",
  change_amount: "涨跌额",
  other_nav: "对照净值",
  other_rate: "对照折溢价",
  nav_date: "确认净值日期",
  est_time: "估值时间",
  data_date: "行情日期",
  is_suspended: "停牌状态",
  fund_type: "基金类型",
  market: "市场",
  aum: "规模（亿）",
  on_exchange_shares: "场内份额（万份）",
};
export type Column = keyof typeof labels;
const available = (c: Column) =>
  !publicMarket ||
  (c !== "other_nav" && c !== "other_rate" && c !== "est_time");
const keys = (Object.keys(labels) as Column[]).filter(available);
export const standard = keys.slice(0, 5);
const icons: Record<string, typeof LayoutList> = {
  行情概览: LayoutList,
  净值对照: Columns2,
  成交分析: ChartNoAxesCombined,
  申购与状态: ListChecks,
};
const builtins: Record<string, Column[]> = {
  行情概览: standard,
  净值对照: [
    "close",
    "nav",
    "other_nav",
    "other_rate",
    "avg_premium_3d",
    "amount",
  ],
  成交分析: [
    "close",
    "change_pct",
    "change_amount",
    "volume",
    "amount",
    "turnover_rate",
    "on_exchange_shares",
  ],
  申购与状态: [
    "close",
    "nav",
    "purchase_status",
    "is_suspended",
    "fund_type",
    "market",
    "data_date",
  ],
};
export const groups: Record<string, Column[]> = {
  [publicMarket ? "确认净值" : "确认与估算"]: [
    "nav",
    "other_nav",
    "other_rate",
    "nav_date",
    "est_time",
    "avg_premium_3d",
  ],
  场内交易: [
    "close",
    "change_pct",
    "change_amount",
    "amount",
    "volume",
    "turnover_rate",
    "data_date",
  ],
  基金与申购: [
    "purchase_status",
    "is_suspended",
    "fund_type",
    "market",
    "aum",
    "on_exchange_shares",
  ],
};
const aliases = new Map<string, Column>([
  ["price", "close"],
  ["est_nav", "other_nav"],
  ["est_premium_rate", "other_rate"],
  ["trade_date", "data_date"],
]);
function canonical(raw: string): Column | undefined {
  const key = keys.find((k) => k === raw) ?? aliases.get(raw);
  return key && available(key) ? key : undefined;
}
function decode(order: string[]) {
  return [...new Set(order.map(canonical).filter((k): k is Column => !!k))];
}
const values = z.array(z.string());
const legacy = z.object({
  order: values.optional(),
  visible: z.record(z.string(), z.boolean()).optional(),
});
export function readColumns(config: unknown): Column[] {
  const stored = z.object({ jkc_web_v1: values }).safeParse(config);
  if (stored.success) return decode(stored.data.jkc_web_v1);
  if (Array.isArray(config) && values.safeParse(config).success) {
    const k = decode(config);
    return k.length ? k : standard;
  }
  const v = legacy.safeParse(config);
  if (!v.success || (!v.data.order && !v.data.visible)) return standard;
  const active = new Set<Column>([
    "close",
    "nav",
    "other_nav",
    "avg_premium_3d",
    "amount",
    "purchase_status",
    "is_suspended",
    "data_date",
    "fund_type",
  ]);
  for (const [raw, on] of Object.entries(v.data.visible ?? {})) {
    const key = canonical(raw);
    if (key) {
      if (on) active.add(key);
      else active.delete(key);
    }
  }
  return decode([...(v.data.order ?? []), ...keys]).filter((k) =>
    active.has(k),
  );
}
const guestKey = publicMarket
  ? "jkc_public_columns_v1"
  : "jkc_guest_columns_v2";
export function guestPreferences() {
  try {
    const saved = localStorage.getItem(guestKey);
    if (saved) return JSON.parse(saved) as unknown;
    if (publicMarket) return null;
    const old = JSON.parse(localStorage.getItem("lof_column_prefs_v1") ?? "{}");
    return {
      ...old,
      jkc_presets: JSON.parse(
        localStorage.getItem("lof_column_presets_v1") ?? "[]",
      ),
    };
  } catch {
    return null;
  }
}
type Preset = { name: string; columns: Column[] };
const presetSchema = z.array(
  z
    .object({
      name: z.string().trim().min(1).max(32),
      columns: values.optional(),
    })
    .passthrough()
    .catch({ name: "" }),
);
export function presets(config: unknown): Preset[] {
  const parsed = z.object({ jkc_presets: presetSchema }).safeParse(config);
  if (!parsed.success) return [];
  return parsed.data.jkc_presets
    .filter((x) => x.name)
    .map((x) => ({
      name: x.name,
      columns: x.columns ? decode(x.columns) : readColumns(x),
    }));
}
export function columnConfig(
  original: unknown,
  draft: Column[],
  items: Preset[],
) {
  const base =
    original && typeof original === "object" && !Array.isArray(original)
      ? original
      : original == null
        ? {}
        : { legacy: original };
  return { ...base, jkc_web_v1: draft, jkc_presets: items };
}
export function Columns({
  selected,
  auth,
  apply,
  close,
  fail,
  estimated,
}: {
  selected: Column[];
  auth?: Session;
  apply: (v: Column[]) => void;
  close: () => void;
  fail: (e: unknown, s: Session) => void;
  estimated: boolean;
}) {
  const [draft, change] = useState(selected),
    [busy, wait] = useState(!!auth),
    [error, say] = useState(""),
    [note, announce] = useState("");
  const [items, setItems] = useState(() =>
    auth ? [] : presets(guestPreferences()),
  );
  const [name, rename] = useState(""),
    [active, setActive] = useState<Column>(),
    [over, target] = useState<Column>();
  const current = useRef<Settings>(undefined),
    alive = useRef(true);
  const [chosen, pick] = useState(-1);
  const [confirm, ask] = useState<"remove" | "replace">();
  const title = (c: Column) =>
    c === "nav"
      ? estimated
        ? "估算净值"
        : "确认净值"
      : c === "other_nav"
        ? estimated
          ? "确认净值"
          : "估算净值"
        : c === "other_rate"
          ? estimated
            ? "确认折溢价"
            : "估算折溢价"
          : labels[c];
  useEffect(() => {
    alive.current = true;
    const ctl = new AbortController();
    if (auth)
      request("settings", { auth, signal: ctl.signal })
        .then(({ data }) => {
          if (ctl.signal.aborted) return;
          current.current = settings.parse(data);
          change(readColumns(current.current.columns_config));
          setItems(presets(current.current.columns_config));
        })
        .catch((e) => {
          if (!ctl.signal.aborted) {
            say("无法读取账号预设，请关闭后重试。");
            fail(e, auth);
          }
        })
        .finally(() => {
          if (!ctl.signal.aborted) wait(false);
        });
    return () => {
      alive.current = false;
      ctl.abort();
    };
  }, [auth]);
  function move(c: Column, i: number) {
    const from = draft.indexOf(c);
    if (busy || from < 0 || i < 0 || i >= draft.length || from === i) return;
    const next = draft.slice();
    next.splice(from, 1);
    next.splice(i, 0, c);
    change(next);
    announce(title(c) + "已移至第 " + (i + 1) + " 列");
  }
  function toggle(c: Column) {
    change(draft.includes(c) ? draft.filter((k) => k !== c) : [...draft, c]);
  }
  function usePreset(value: Column[], idx = -1) {
    say("");
    change(value);
    pick(idx);
    ask(undefined);
    rename("");
    announce("预设已载入，应用后生效");
  }
  function savePreset() {
    if (
      !name.trim() ||
      items.some((x) => x.name === name.trim()) ||
      Object.hasOwn(builtins, name.trim())
    )
      return say("请输入不重复的预设名称");
    setItems([...items, { name: name.trim(), columns: draft }]);
    pick(items.length);
    rename("");
    say("");
    announce("已添加预设，应用后生效");
  }
  async function submit() {
    wait(true);
    say("");
    try {
      if (auth) {
        if (!current.current) throw Error();
        const fresh = settings.parse(
          (await request("settings", { auth })).data,
        );
        if (!alive.current) return;
        if (
          JSON.stringify(fresh.columns_config) !==
          JSON.stringify(current.current.columns_config)
        ) {
          say("指标设置已在别处变更，请关闭后重新打开。");
          return;
        }
        const body: Settings = {
          ...fresh,
          columns_config: columnConfig(fresh.columns_config, draft, items),
        };
        const saved = settings.parse(
          (await request("settings", { auth, method: "PUT", body })).data,
        );
        if (!alive.current) return;
        apply(readColumns(saved.columns_config));
      } else {
        try {
          localStorage.setItem(
            guestKey,
            JSON.stringify(columnConfig(null, draft, items)),
          );
        } catch {
          say("浏览器无法保存本机指标，请检查存储权限。");
          return;
        }
        apply(draft);
      }
      close();
    } catch (e) {
      if (alive.current) {
        say(message(e));
        if (auth) fail(e, auth);
      }
    } finally {
      if (alive.current) wait(false);
    }
  }
  return (
    <Modal title="指标设置" close={busy ? undefined : close}>
      <div className="columnPanel">
        <p>
          {auth ? "预设保存到当前账号。" : "游客预设只保存在本机。"}
          基金名称和当前折溢价固定显示。
        </p>
        <fieldset disabled={busy}>
          <div className="templates" role="group" aria-label="常用预设">
            {Object.entries(builtins).map(([n, cols]) => {
              if (!cols.every(available)) return null;
              const Icon = icons[n] ?? LayoutList;
              return (
                <button
                  key={n}
                  aria-pressed={draft.join() === cols.join()}
                  onClick={() => usePreset(cols)}
                >
                  <Icon aria-hidden />
                  {n}
                </button>
              );
            })}
          </div>
          {items.length > 0 && (
            <div className="savedViews">
              <select
                aria-label="我的预设"
                value={chosen}
                onChange={(e) => {
                  const i = Number(e.target.value);
                  if (i < 0) {
                    pick(-1);
                    ask(undefined);
                  } else usePreset(items[i]!.columns, i);
                }}
              >
                <option value="-1">我的预设</option>
                {items.map((x, i) => (
                  <option key={i} value={i}>
                    {x.name}
                  </option>
                ))}
              </select>
              {chosen >= 0 && (
                <>
                  <button onClick={() => ask("replace")}>更新</button>
                  <button onClick={() => ask("remove")}>删除</button>
                </>
              )}
            </div>
          )}
          {confirm && (
            <div className="line">
              <span>
                {confirm === "remove" ? "移除此预设？" : "用当前列覆盖？"}
              </span>
              <button
                onClick={() => {
                  if (confirm === "remove") {
                    setItems(items.filter((_, i) => i !== chosen));
                    pick(-1);
                  } else
                    setItems(
                      items.map((x, i) =>
                        i === chosen ? { ...x, columns: draft } : x,
                      ),
                    );
                  ask(undefined);
                  announce("已更新预设，应用后生效");
                }}
              >
                确认
              </button>
              <button onClick={() => ask(undefined)}>取消</button>
            </div>
          )}
          <div className="savedViews">
            <input
              aria-label="预设名称"
              onKeyDown={(e) => {
                if (
                  e.key === "Enter" &&
                  !e.nativeEvent.isComposing &&
                  name.trim()
                ) {
                  e.preventDefault();
                  savePreset();
                }
              }}
              placeholder="输入新预设名称"
              value={name}
              maxLength={32}
              onChange={(e) => rename(e.target.value)}
            />
            <button onClick={savePreset} disabled={!name.trim()}>
              另存预设
            </button>
          </div>
          <div className="choices">
            <div>
              <h3>已选指标 · {draft.length}</h3>
              <small id="moveHint">
                点箭头或拖动排序。键盘可用 Alt + ↑ / ↓。
              </small>
              {draft.map((c, i) => (
                <div
                  key={c}
                  data-col={c}
                  className={"chosenRow" + (over === c ? " dropping" : "")}
                  draggable={!busy}
                  onDragStart={(e) => {
                    e.dataTransfer.effectAllowed = "move";
                    e.dataTransfer.setData("text/plain", c);
                    setActive(c);
                  }}
                  onDragOver={(e) => {
                    if (active) {
                      e.preventDefault();
                      target(c);
                    }
                  }}
                  onDragEnd={() => {
                    setActive(undefined);
                    target(undefined);
                  }}
                  onDrop={(e) => {
                    e.preventDefault();
                    if (active) move(active, i);
                    target(undefined);
                    setActive(undefined);
                  }}
                >
                  <GripVertical aria-hidden />
                  <span className="rank" aria-hidden>
                    {i + 1}
                  </span>
                  <label>
                    <input
                      type="checkbox"
                      checked
                      onChange={() => toggle(c)}
                      aria-describedby="moveHint"
                      aria-keyshortcuts="Alt+ArrowUp Alt+ArrowDown"
                      onKeyDown={(e) => {
                        if (
                          e.altKey &&
                          (e.key === "ArrowUp" || e.key === "ArrowDown")
                        ) {
                          e.preventDefault();
                          move(c, i + (e.key === "ArrowUp" ? -1 : 1));
                          const el = e.currentTarget;
                          requestAnimationFrame(() => {
                            el.focus({ preventScroll: true });
                            el.closest(".chosenRow")?.scrollIntoView({
                              block: "nearest",
                            });
                          });
                        }
                      }}
                    />
                    {title(c)}
                  </label>
                  <button
                    aria-label={"上移" + title(c)}
                    disabled={i === 0}
                    onClick={() => move(c, i - 1)}
                  >
                    <ArrowUp />
                  </button>
                  <button
                    aria-label={"下移" + title(c)}
                    disabled={i === draft.length - 1}
                    onClick={() => move(c, i + 1)}
                  >
                    <ArrowDown />
                  </button>
                </div>
              ))}
              {!draft.length && <p>只显示固定列。</p>}
            </div>
            <div>
              {Object.entries(groups).map(([group, cols]) => {
                const rest = cols.filter(
                  (c) => available(c) && !draft.includes(c),
                );
                return rest.length ? (
                  <section key={group}>
                    <h3>{group}</h3>
                    {rest.map((c) => (
                      <label key={c}>
                        <input
                          type="checkbox"
                          checked={false}
                          onChange={() => toggle(c)}
                        />
                        {title(c)}
                      </label>
                    ))}
                  </section>
                ) : null;
              })}
            </div>
          </div>
        </fieldset>
      </div>
      <p role="status" aria-atomic="true">
        {error || note}
      </p>
      <div className="columnActions">
        <button disabled={busy} onClick={() => usePreset(standard)}>
          恢复默认
        </button>
        <button
          disabled={busy || (!!auth && !current.current) || !!confirm}
          className="primary"
          onClick={submit}
        >
          {auth ? "保存指标" : "应用指标"}
        </button>
      </div>
    </Modal>
  );
}
