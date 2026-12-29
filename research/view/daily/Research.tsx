import { useState, type ReactNode } from "react";
import {
  CircleHelp,
  Compass,
  Database,
  ChartNoAxesCombined,
  Clock3,
  Search,
  ChevronLeft,
  ChevronRight,
} from "lucide-react";
import type { Fund, Snapshot } from "./contract";
import { Exposures, Audit, Coverage, fmt, signed } from "./Charts";
import "../style.css";
import "./daily.css";
const general = {
  input_missing: "缺少已核验的净值、指数或分红拆分资料。",
  bounds_invalid: "未能核实不同风格组合带来的估值差异。",
  no_release: "本周没有可用的上周签收模型。",
  expired: "数据已过期，等待新一批核验。",
  insufficient_history: "已核对误差或历史风险样本不足。",
  unqualified: "模型仍在内部验证，本期未获展示资格。",
  pending: "本次输入还没有完成核验。",
};
const hold = {
  ...general,
  anchor_better:
    "本次估算的误差预算不低于沿用已披露净值的历史误差，暂不提供估算值。",
  risk_high: "本次误差预算高于近期中位数，暂不提供估算值。",
};
const side = {
  ...general,
  premium: "成交价高于模型估算，价差超过历史误差参考值的两倍。",
  discount: "成交价低于模型估算，价差超过历史误差参考值的两倍。",
  price_missing: "没有同一时点可核验的场内成交价，无法计算方向。",
  price_expired: "成交价已超过有效时限，无法计算方向。",
  parity: "成交价与内部估算持平，方向未定。",
  crosses_parity: "价差未超过门槛，且成交价落在近优风格估值范围内，方向未定。",
  abstain: "价差未超过历史误差参考值的两倍，方向未定。",
};
function Quote({ f, data }: { f: Fund; data: Snapshot }) {
  const {
    nav: n,
    anchor: a,
    price,
    nominal_bp: bp,
    adjusted_bp: est,
    direction: d,
  } = f;
  const direct = d === "premium" || d === "discount";
  const title =
    d === "premium" ? "估算溢价" : d === "discount" ? "估算折价" : "暂不判断";
  const diff = (v: number) => (
    <>
      <strong>{signed(v / 100)}%</strong>
      <span>{signed(v)} 基点</span>
    </>
  );
  const valid = n.status === "accepted";
  return (
    <section className="summary">
      <div className="row">
        <h2>
          {f.name}
          <em>
            {f.code} · {f.kind}
          </em>
        </h2>
        <span className="badge">
          <Clock3 />
          {data.mode === "reference" ? "资料核对" : "决策时点"} {data.day}{" "}
          {data.clock}
        </span>
      </div>
      <div className={"metrics" + (est == null ? " three" : "")}>
        <div>
          已披露净值（元）<strong>{a ? fmt(a.value, 4) : "—"}</strong>
          <span>{a?.date ?? "暂无可核实净值"}</span>
        </div>
        <div>
          场内成交价（元）<strong>{price != null ? fmt(price, 4) : "—"}</strong>
          <span>
            {f.price_time ??
              (d === "price_expired" ? "报价已过期" : "无有效成交价")}
          </span>
        </div>
        <div>
          名义折溢价
          {bp != null ? (
            diff(bp)
          ) : (
            <>
              <strong>—</strong>
              <span>缺少比较依据</span>
            </>
          )}
        </div>
        {est != null && <div>估算折溢价{diff(est)}</div>}
      </div>
      <div className="conclusions">
        <div aria-label="净值估算" role="group">
          <h3>
            <ChartNoAxesCombined />
            净值估算
          </h3>
          {valid ? (
            <>
              <strong>
                {fmt(n.estimate, 4)} <span>元 / 份</span>
              </strong>
              <p>
                历史误差参考区间{" "}
                <b>
                  {fmt(n.empirical.lower, 4)} – {fmt(n.empirical.upper, 4)}
                </b>{" "}
                元
              </p>
              <p>取 {n.empirical.n} 个可见误差的第 5 和第 95 百分位。</p>
            </>
          ) : (
            <>
              <strong className="muted">暂不估算</strong>
              <p>
                {hold[n.status]}
                {a
                  ? "目前沿用 " +
                    a.date +
                    " 已披露净值 " +
                    fmt(a.value, 4) +
                    " 元。"
                  : "目前没有可沿用的净值。"}
              </p>
            </>
          )}
        </div>
        <div aria-label="折溢价方向" role="group">
          <h3>
            <Compass />
            折溢价方向<span className="strict">两倍误差规则</span>
          </h3>
          <strong className={direct ? d : "muted"}>{title}</strong>
          <p>{side[d]}</p>
          {valid && !direct && <p>净值估算单独筛选，不能据此推断方向。</p>}
          {!valid && direct && <p>方向单独通过检验，本次不公布内部点值。</p>}
        </div>
      </div>
    </section>
  );
}
function Info({ f, data: d }: { f: Fund; data: Snapshot }) {
  const nav = f.nav,
    model = d.model;
  return (
    <>
      <details>
        <summary>
          <CircleHelp />
          如何理解估算与可信度？
        </summary>
        <p>
          回答代表本次通过预设规则。没有通过就不判断，筛选标准不能保证准确率。名义折溢价按成交价相对已披露净值计算，估算折溢价改用已通过筛选的估算值。1
          基点等于 0.01 个百分点。
        </p>
        <p>
          净值估算不使用场内价格。我们用约束最小二乘法（CLS）拟合基金随指数变化的幅度，再用近期已知误差和多组拟合相近的权重衡量不确定性。估算的误差预算要低于沿用净值的历史误差，且不高于自身近期中位数。
        </p>
        <p>
          方向另用已核实的成交价。在严格规则下，价差和历史误差都按自然对数基点计。将价差绝对值除以同一基金、同一时点历史绝对误差的第
          90 百分位（最低 1 基点），只有倍数严格大于 2
          才回答。倍数用于筛选，不能换算为单次准确概率。
        </p>
        {nav.status === "accepted" && (
          <p>
            本次近优风格估值
            {fmt(nav.lower, 4) === fmt(nav.upper, 4)
              ? "在四位小数下均约为 " + fmt(nav.estimate, 4)
              : "范围为 " + fmt(nav.lower, 4) + " – " + fmt(nav.upper, 4)}{" "}
            元。该范围衡量可替代权重的差异。上方参考区间来自过往误差，两者都没有固定覆盖承诺。
          </p>
        )}
        <p>
          每个时点独立校准，最多取最近 126 次有效观察，至少需要 60
          次。误差校准也包含当时未公布但后来取得首次披露值的内部估算。图中只核对实际回答，误差按估算值与首次披露值之比的自然对数绝对值乘一万计算。
        </p>
        <p>
          未取得初版凭据的回答，在第五个后续交易日 15:05
          之前列为待披露，之后列为无法核对。补到可核验初版后据实更新，披露修订不替换初版。
        </p>
      </details>
      <details>
        <summary>
          <Database />
          数据来源、展示权限与版本
        </summary>
        <p>
          {d.source}。
          {d.scope === "local"
            ? "本地研究专用，回补数据不证明最早公布时刻，未获对外展示授权。"
            : d.scope === "paper"
              ? "合成示例中的基金、模型输入和时点均为模拟，未连接实盘。"
              : "仅展示授权范围内的衍生指标和允许展示的参考数据。"}
          所有时间均为北京时间。
        </p>
        {model ? (
          <p>
            {model.status === "candidate"
              ? "本地候选，拟于 " + model.from + " 所在周使用，尚未发布。"
              : "本周模型自 " +
                model.from +
                " 生效，至 " +
                model.until +
                " 零时失效。"}
            签收时间 {model.sealed}。训练指数截至 {model.training_end}
            ，债券指数统一滞后一个交易日。
          </p>
        ) : (
          <p>本次无已签收的周模型。</p>
        )}
        <dl>
          {[
            ["快照", d.version],
            ["系列", d.series],
            ["方向策略", d.strategy],
            ["规则", d.rule],
            ["日历", d.calendar],
            ["周模型", model?.version],
            ["本期拟合", f.style?.version],
            ["上周拟合", f.style?.previous_version],
          ].map(
            ([k, v]) =>
              v && (
                <div key={k}>
                  <dt>{k}</dt>
                  <dd>{v}</dd>
                </div>
              ),
          )}
        </dl>
      </details>
    </>
  );
}
export function Brand() {
  return (
    <header>
      <div>
        <ChartNoAxesCombined />
        金快查<span>基金研究</span>
      </div>
    </header>
  );
}
export function Research({
  data,
  study,
}: {
  data: Snapshot;
  study?: ReactNode;
}) {
  const [code, pick] = useState(data.funds[0].code),
    [query, search] = useState(""),
    [open, show] = useState(false);
  const i = Math.max(
      0,
      data.funds.findIndex((x) => x.code === code),
    ),
    f = data.funds[i];
  const pool = data.funds.filter((x) =>
    (x.name + x.code + x.kind)
      .toLowerCase()
      .includes(query.trim().toLowerCase()),
  );
  function choose(c: string) {
    pick(c);
    show(false);
    search("");
  }
  const scope =
    data.scope === "paper"
      ? study
        ? "研究演示 · 所有基金与报价均为合成案例"
        : "合成验收 · 不含真实行情"
      : data.scope === "local"
        ? "本机研究 · 尚未获对外展示授权"
        : "仅展示已授权数据";
  return (
    <main className="daily">
      <div className="row headline">
        <div>
          <h1>持仓风格与估值</h1>
          <p>{scope} · 北京时间</p>
        </div>
        <div className="toolbar">
          <div
            className="search"
            onBlur={(e) => {
              if (!e.currentTarget.contains(e.relatedTarget)) show(false);
            }}
            onKeyDown={(e) => {
              if (e.key === "Escape") {
                show(false);
                search("");
              }
            }}
          >
            <label>
              <Search />
              <input
                aria-label="搜索基金名称或代码"
                placeholder="搜索基金名称或代码"
                autoComplete="off"
                value={query}
                onChange={(e) => {
                  search(e.currentTarget.value);
                  show(true);
                }}
                onFocus={() => show(true)}
                onClick={() => show(true)}
                onKeyDown={(e) => {
                  if (
                    e.key === "Enter" &&
                    pool.length &&
                    !e.nativeEvent.isComposing
                  )
                    choose(pool[0].code);
                }}
              />
            </label>
            {open && (
              <aside>
                {pool.slice(0, 40).map((r) => (
                  <button key={r.code} onClick={() => choose(r.code)}>
                    {r.name}
                    <em>{r.code}</em>
                  </button>
                ))}
                {pool.length === 0 && <p>本期没有匹配基金</p>}
                {pool.length > 40 && (
                  <p>共 {pool.length} 只。输入名称或代码可缩小范围。</p>
                )}
              </aside>
            )}
          </div>
          <div className="switch">
            <button
              aria-label="上一只"
              disabled={data.funds.length < 2}
              onClick={() => choose(data.funds.at(i - 1)!.code)}
            >
              <ChevronLeft />
            </button>
            <span>
              {i + 1} / {data.funds.length}
            </span>
            <button
              aria-label="下一只"
              disabled={data.funds.length < 2}
              onClick={() =>
                choose(data.funds[(i + 1) % data.funds.length].code)
              }
            >
              <ChevronRight />
            </button>
          </div>
        </div>
      </div>
      {study && (
        <nav className="cases" aria-label="快速切换案例">
          {(
            [
              [0, "估算溢价"],
              [1, "估算折价"],
              [2, "只答方向"],
              [3, "只估净值"],
              [4, "平价附近"],
              [5, "报价过期"],
              [8, "历史不足"],
            ] as const
          ).map(([j, name]) => (
            <button
              key={j}
              aria-pressed={j === i}
              onClick={() => choose(data.funds[j].code)}
            >
              {name}
            </button>
          ))}
          <a href="#evidence" aria-label="查看历史检验">
            历史检验
          </a>
        </nav>
      )}
      {data.stale && (
        <p className="notice" role="status">
          本次决策已过期。只保留可核实的历史资料。
        </p>
      )}
      <article key={f.code}>
        <div aria-live="polite">
          <Quote f={f} data={data} />
        </div>
        <div className="grid">
          <Exposures f={f} data={data} />
          <Audit recent={f.recent} />
        </div>
        <Coverage recent={f.recent} />
        <Info f={f} data={data} />
      </article>
      {study}
      <footer>
        风格权重是模型估计，不代表真实持仓。所有估算仅供研究，不构成交易建议。
      </footer>
    </main>
  );
}
