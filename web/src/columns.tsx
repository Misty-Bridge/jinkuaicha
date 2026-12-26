import { useState } from "react";
import { ArrowUp, ArrowDown } from "lucide-react";
import { z } from "zod";
import { Modal, settings, type Settings } from "./account";
import { request, message, type Session } from "./api";
const labels = {
  close: "场内价",
  change_pct: "涨跌幅",
  nav: "净值",
  amount: "成交额",
  turnover_rate: "换手率",
  volume: "成交量（手）",
  avg_premium_3d: "三日均溢价",
  purchase_status: "申购状态",
};
export type Column = keyof typeof labels;
const keys = Object.keys(labels) as Column[];
export const standard = keys.slice(0, 5);
export function readColumns(config: unknown) {
  const saved = z
    .object({ jkc_web_v1: z.array(z.enum(keys)) })
    .safeParse(config);
  return saved.success ? [...new Set(saved.data.jkc_web_v1)] : standard;
}
export function Columns({
  selected,
  auth,
  apply,
  close,
  fail,
}: {
  selected: Column[];
  auth?: Session;
  apply: (v: Column[]) => void;
  close: () => void;
  fail: (e: unknown, s: Session) => void;
}) {
  const [draft, change] = useState(selected),
    [busy, wait] = useState(false),
    [error, say] = useState("");
  function move(c: Column, delta: number) {
    const rows = draft.slice(),
      i = rows.indexOf(c);
    rows.splice(i, 1);
    rows.splice(i + delta, 0, c);
    change(rows);
  }
  async function submit() {
    wait(true);
    try {
      if (auth) {
        const current = settings.parse(
          (await request("settings", { auth })).data,
        );
        const original = current.columns_config;
        const base =
          original && typeof original === "object" && !Array.isArray(original)
            ? original
            : original == null
              ? {}
              : { legacy: original };
        const body: Settings = {
          ...current,
          columns_config: { ...base, jkc_web_v1: draft },
        };
        const saved = settings.parse(
          (await request("settings", { auth, method: "PUT", body })).data,
        );
        apply(readColumns(saved.columns_config));
      } else apply(draft);
      close();
    } catch (e) {
      say(message(e));
      if (auth) fail(e, auth);
    } finally {
      wait(false);
    }
  }
  return (
    <Modal title="指标设置" close={busy ? undefined : close}>
      <p>
        基金名称与折溢价固定显示。勾选其他指标，用箭头调整顺序。
        {auth ? "保存到当前账号。" : "游客设置仅在本页有效。"}
      </p>
      {[...draft, ...keys.filter((k) => !draft.includes(k))].map((c, i) => (
        <div key={c} className="line">
          <label>
            <input
              type="checkbox"
              checked={draft.includes(c)}
              disabled={busy}
              onChange={(e) =>
                change(
                  e.target.checked
                    ? [...draft, c]
                    : draft.filter((k) => k !== c),
                )
              }
            />
            {labels[c]}
          </label>
          {draft.includes(c) && (
            <span>
              <button
                disabled={busy || i === 0}
                aria-label={"上移" + labels[c]}
                onClick={() => move(c, -1)}
              >
                <ArrowUp />
              </button>
              <button
                disabled={busy || i === draft.length - 1}
                aria-label={"下移" + labels[c]}
                onClick={() => move(c, 1)}
              >
                <ArrowDown />
              </button>
            </span>
          )}
        </div>
      ))}
      <p role="status">{error}</p>
      <div className="line">
        <button disabled={busy} onClick={() => change(standard)}>
          恢复默认
        </button>
        <button disabled={busy} className="primary" onClick={submit}>
          {auth ? "保存指标" : "应用指标"}
        </button>
      </div>
    </Modal>
  );
}
export { labels };
