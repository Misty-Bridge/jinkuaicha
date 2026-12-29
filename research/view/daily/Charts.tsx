import { useState } from "react";
import {
  Activity,
  ChartPie,
  ChevronDown,
  ClipboardCheck,
  Layers3,
} from "lucide-react";
import type { Fund, Recent, Snapshot } from "./contract";
const series: Record<string, string> = {
  sh000300: "沪深300",
  sh000016: "上证50",
  sh000905: "中证500",
  sh000852: "中证1000",
  sz399006: "创业板指",
  sh000928: "中证能源",
  sh000932: "中证主要消费",
  sh000933: "中证医药卫生",
  sh000012: "上证国债",
  sh000013: "上证企业债",
  sh000022: "上证公司债",
  sh000061: "上证企债30",
};
const colors = [
  "#087e80",
  "#4569cc",
  "#daa142",
  "#8765bf",
  "#5baf96",
  "#c8614b",
  "#8899ae",
  "#355575",
  "#48a1c4",
  "#ae6c84",
  "#89a54b",
  "#8c6f4d",
];
export const fmt = (v: number, k = 2) => Number(v.toFixed(k)).toFixed(k);
export const signed = (v: number, k = 2) =>
  (Number(v.toFixed(k)) > 0 ? "+" : "") + fmt(v, k);
export function Exposures({ f, data }: { f: Fund; data: Snapshot }) {
  const [all, expand] = useState(false),
    [groups, group] = useState(false);
  const fit = f.style,
    m = data.model;
  if (!fit || !m)
    return (
      <section>
        <h2>
          <Layers3 />
          指数风格暴露
        </h2>
        <p>本期没有通过验证的权重。拟合指标和周变动暂不可用。</p>
      </section>
    );
  const changing = !!fit.previous;
  const current = m.status === "active";
  const grouped = new Map<string, { weight: number; last: number }>();
  data.ids.forEach((id, i) => {
    const plain = id.split(":")[0],
      name = groups
        ? id.endsWith(":lag1")
          ? "债券指数"
          : i < 5
            ? "宽基指数"
            : "行业指数"
        : (series[plain] ?? plain);
    const row = grouped.get(name) ?? { weight: 0, last: 0 };
    row.weight += fit.weights[i];
    row.last += fit.previous?.[i] ?? 0;
    grouped.set(name, row);
  });
  const rows = Array.from(grouped, ([name, v]) => ({ name, ...v })).sort(
    (a, b) => b.weight - a.weight,
  );
  const tiny = (x: (typeof rows)[number]) =>
    x.weight < 0.00005 && x.last < 0.00005;
  const count = rows.filter(tiny).length;
  let sum = 0;
  return (
    <section className="exposure">
      <div className="row">
        <h2>
          <Layers3 />
          指数风格暴露
        </h2>
        <div className="tabs" aria-label="查看指数暴露">
          {["指数", "类别"].map((label, i) => (
            <button
              key={label}
              aria-pressed={groups === (i === 1)}
              onClick={() => {
                group(i === 1);
                expand(false);
              }}
            >
              {label}
            </button>
          ))}
        </div>
      </div>
      <p>
        {current ? "本周模型 · " + m.from + " 起" : "下周研究候选 · 未生效"}
        ，权重来自历史收益拟合。
      </p>
      <div className="composition">
        <div className="ring" aria-hidden="true">
          <svg viewBox="0 0 120 120">
            {rows.map(({ weight, name }, i) => {
              const offset = sum;
              sum += weight * 100;
              return (
                <circle
                  key={name}
                  cx="60"
                  cy="60"
                  r="51"
                  fill="none"
                  pathLength="100"
                  stroke={colors[i % colors.length]}
                  strokeWidth="13"
                  strokeDasharray={weight * 100 + " 100"}
                  strokeDashoffset={-offset}
                  transform="rotate(-90 60 60)"
                />
              );
            })}
          </svg>
          <div>
            <strong>{fmt(rows[0].weight * 100, 1)}%</strong>最大暴露
          </div>
        </div>
        <div className="wt">
          <table aria-label="权重与周变动">
            <thead>
              <tr>
                <th>{groups ? "类别" : "指数"}</th>
                <th>权重</th>
                <th>周变动</th>
              </tr>
            </thead>
            <tbody>
              {rows.map((x, i) =>
                !all && tiny(x) ? null : (
                  <tr key={x.name}>
                    <td>
                      <i style={{ background: colors[i % colors.length] }} />
                      {x.name}
                    </td>
                    <td>{fmt(x.weight * 100)}%</td>
                    <td>
                      {changing ? signed((x.weight - x.last) * 100) : "—"}
                    </td>
                  </tr>
                ),
              )}
            </tbody>
          </table>
          {count > 0 && (
            <button
              className="zero"
              aria-expanded={all}
              onClick={() => expand(!all)}
            >
              {all ? "收起" : "展开"}零权重项（{count}）<ChevronDown />
            </button>
          )}
        </div>
      </div>
      <div className="fit">
        <div>
          <span>拟合天数</span>
          <b>{fit.n} 天</b>
        </div>
        <div>
          <span>拟合优度 R²</span>
          <b>{fit.r2 != null ? fmt(fit.r2, 4) : "—"}</b>
        </div>
        <div>
          <span>均方根误差</span>
          <b>{fmt(fit.rmse_bp, 1)} 基点</b>
        </div>
      </div>
      <footer>
        拟合期 {fit.from} 至 {fit.to}。
        {changing
          ? "周变动为本周减上周，单位为百分点。"
          : "缺少可比的上周签收权重，周变动留空。"}
        拟合优度只描述历史收益，不能当作持仓披露或预测准确率。
      </footer>
    </section>
  );
}
function Errors({ rows }: { rows: Recent["errors"] }) {
  const [limit, choose] = useState(20),
    [cursor, select] = useState<number>();
  const h = rows.slice(-limit);
  const end = h.length - 1,
    i = Math.min(cursor ?? end, end);
  if (!h.length)
    return (
      <p className="blank">
        尚无可核对的估算误差。只有已回答且取得首次披露值的样本才会进入图表。
      </p>
    );
  const half = Math.max(...h.map((v) => v[1]), 0.1) / 2;
  const unit = 10 ** Math.floor(Math.log10(half));
  const middle = Number(
    (
      ([1, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10].find((v) => v * unit >= half) ??
        10) * unit
    ).toPrecision(8),
  );
  const max = middle * 2;
  const left = Math.max(
    45,
    14 + Math.max(String(max).length, String(middle).length) * 10,
  );
  const width = 430 - left,
    w = width / h.length;
  const x = (i: number) => left + w * (i + 0.5),
    y = (v: number) => 154 - (121 * v) / max;
  const current = h[i];
  const desc = current[0] + " · " + fmt(current[1]) + " 基点";
  return (
    <>
      <div className="row graph-label">
        <p>按已核对的日期排列</p>
        <div className="tabs">
          {[20, 60, 126].map((n) => (
            <button
              key={n}
              aria-pressed={limit === n}
              onClick={() => {
                choose(n);
                select(undefined);
              }}
            >
              近 {n} 次
            </button>
          ))}
        </div>
      </div>
      <div className="plot">
        <svg viewBox="0 0 440 168" aria-hidden="true">
          <text x="0" y="14.5" className="yunit">
            基点
          </text>
          {[max, middle, 0].map((v) => (
            <g key={v}>
              <text
                className="ytick"
                x={left - 10}
                y={y(v)}
                textAnchor="end"
                dominantBaseline="central"
              >
                {v}
              </text>
              <line
                x1={left}
                x2="430"
                y1={y(v)}
                y2={y(v)}
                stroke={v ? "#d5e0e9" : "#98aebb"}
                strokeDasharray={v ? "4 4" : ""}
              />
            </g>
          ))}
          {h.map(([day, v], k) => (
            <rect
              key={day}
              x={x(k) - Math.min(14, w * 0.65) / 2}
              y={y(v)}
              height={154 - y(v)}
              width={Math.min(14, w * 0.65)}
              rx="1"
              fill={k === i ? "#086964" : "#9acad0"}
            />
          ))}
          <path
            d={"M" + x(i) + " 26V155"}
            stroke="#106f70"
            strokeDasharray="4 4"
          />
          <circle cx={x(i)} cy={y(current[1])} r="4" fill="#096f70" />
        </svg>
        <input
          type="range"
          style={{
            left: (left / 440) * 100 + "%",
            width: (width / 440) * 100 + "%",
          }}
          aria-label="逐日查看已核对误差"
          min={0}
          max={Math.max(0, end)}
          value={i}
          aria-valuetext={desc}
          onChange={(e) => select(Number(e.currentTarget.value))}
          onPointerMove={(e) => {
            const b = e.currentTarget.getBoundingClientRect();
            select(
              Math.max(
                0,
                Math.min(
                  end,
                  Math.floor(((e.clientX - b.left) / b.width) * h.length),
                ),
              ),
            );
          }}
        />
      </div>
      <div
        className="row axis"
        style={{ paddingLeft: (left / 440) * 100 + "%" }}
      >
        <span>{h[0][0]}</span>
        <span>{h.at(-1)?.[0]}</span>
      </div>
      <output className="readout">{desc}</output>
    </>
  );
}
export function Audit({ recent: r }: { recent?: Recent }) {
  return (
    <section className="checks">
      <h2>
        <Activity />
        已核对估算误差
      </h2>
      {!r ? (
        <div className="waiting">
          <ChartPie />
          <h3>尚未形成可核对的记录</h3>
          <p>
            开始按时点记录估算后，只有取得可验证的首次披露值，才能核对误差。回补的历史数据不能代替当时的记录。
          </p>
        </div>
      ) : (
        <>
          <p>
            {r.nav.mae_bp != null ? (
              <>
                <b>{fmt(r.nav.mae_bp)} 基点</b> · {r.nav.checked}{" "}
                次已核对估算的平均绝对对数误差
              </>
            ) : (
              <>已核对 {r.nav.checked} 次。样本未满 60 次，暂不汇总平均误差。</>
            )}
          </p>
          <Errors rows={r.errors} />
        </>
      )}
      {!!r?.errors.length && (
        <footer>
          柱越低，估算越接近首次披露值。只绘制已核对的回答，未核对的日期不补零。悬停、轻触或用方向键读值。
        </footer>
      )}
    </section>
  );
}
export function Coverage({ recent: r }: { recent?: Recent }) {
  if (!r) return null;
  const keys = [
    ["数据齐全", "complete"],
    ["实际回答", "answered"],
    ["已核对", "checked"],
    ["待披露", "pending"],
    ["无法核对", "unavailable"],
  ] as const;
  return (
    <section className="account">
      <div className="row">
        <h2>
          <ClipboardCheck />
          近期回答记录
        </h2>
        <p>
          {r.from} 至 {r.to}，同一时段共 {r.base} 次观察。
        </p>
      </div>
      <table className="wide" aria-label="回答记录与核对状态">
        <thead>
          <tr>
            <th>项目</th>
            {keys.map(([name, k]) => (
              <th key={k}>{name}</th>
            ))}
            <th>回答占比</th>
          </tr>
        </thead>
        <tbody>
          {[r.nav, r.direction].map((a, i) => (
            <tr key={i}>
              <td>{i ? "折溢价方向" : "净值估算"}</td>
              {keys.map(([, k]) => (
                <td key={k}>
                  {a[k]}
                  {k === "answered" || k === "complete"
                    ? " / " + r.base
                    : " 次"}
                </td>
              ))}
              <td>{fmt((a.answered / r.base) * 100, 1)}%</td>
            </tr>
          ))}
        </tbody>
      </table>
      <table className="narrow" aria-label="回答记录与核对状态">
        <thead>
          <tr>
            <th>状态</th>
            <th>净值估算</th>
            <th>折溢价方向</th>
          </tr>
        </thead>
        <tbody>
          {keys.map(([label, k]) => (
            <tr key={k}>
              <td>{label}</td>
              {[r.nav, r.direction].map((a, i) => (
                <td key={i}>
                  {a[k]}
                  {k === "answered" || k === "complete"
                    ? " / " + r.base
                    : " 次"}
                </td>
              ))}
            </tr>
          ))}
          <tr>
            <td>回答占比</td>
            {[r.nav, r.direction].map((a, i) => (
              <td key={i}>{fmt((a.answered / r.base) * 100, 1)}%</td>
            ))}
          </tr>
        </tbody>
      </table>
      <p className="unverified">
        未核对的回答中，净值估算 {r.nav.pending + r.nav.unavailable}{" "}
        次，方向判断 {r.direction.pending + r.direction.unavailable}{" "}
        次。未核对数等于待披露与无法核对之和。
      </p>
      <div className="row directionTitle">
        <h3>分方向核对</h3>
        <p>同一基金、同一时点、同一规则</p>
      </div>
      <table className="bySide wide" aria-label="分方向核对">
        <thead>
          <tr>
            <th>方向</th>
            <th>回答</th>
            <th>已核对</th>
            <th>错误</th>
            <th>待核</th>
            <th>无法核对</th>
            <th>已核误判率</th>
          </tr>
        </thead>
        <tbody>
          {[r.discount, r.premium].map((item, i) => (
            <tr key={i}>
              <td>估算{i ? "溢价" : "折价"}</td>
              <td>{item.answered} 次</td>
              <td>{item.checked} 次</td>
              <td>{item.wrong} 次</td>
              <td>{item.pending} 次</td>
              <td>{item.unavailable} 次</td>
              <td>
                {item.checked >= 60
                  ? fmt((item.wrong / item.checked) * 100, 1) + "%"
                  : "—"}
              </td>
            </tr>
          ))}
        </tbody>
      </table>
      <table className="bySide narrow" aria-label="分方向核对">
        <thead>
          <tr>
            <th>状态</th>
            <th>估算折价</th>
            <th>估算溢价</th>
          </tr>
        </thead>
        <tbody>
          {(
            [
              ["回答", "answered"],
              ["已核对", "checked"],
              ["错误", "wrong"],
              ["待核", "pending"],
              ["无法核对", "unavailable"],
            ] as const
          ).map(([label, k]) => (
            <tr key={k}>
              <td>{label}</td>
              {[r.discount, r.premium].map((v, i) => (
                <td key={i}>{v[k]} 次</td>
              ))}
            </tr>
          ))}
          <tr>
            <td>已核误判率</td>
            {[r.discount, r.premium].map((item, i) => (
              <td key={i}>
                {item.checked >= 60
                  ? fmt((item.wrong / item.checked) * 100, 1) + "%"
                  : "—"}
              </td>
            ))}
          </tr>
        </tbody>
      </table>
      <p className="unverified">
        每个方向只按已核对的回答计算误判率。少于 60
        次只列次数，平价算误判，未核不计对错。
      </p>
      <footer>
        {r.direction.correct != null
          ? "已核对的 " +
            r.direction.checked +
            " 次方向回答中，" +
            r.direction.correct +
            " 次与首次披露值判定的方向一致。"
          : "已核对方向样本未满 60 次，暂不汇总一致率。"}
        “数据齐全”指满足检验前提的观察。每次回答归入已核对、待披露或无法核对其中一项，未核对不计对错。
      </footer>
    </section>
  );
}
