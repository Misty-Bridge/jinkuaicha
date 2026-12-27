import { computeProfit, quoteResult, costErrors } from "./profit";
import { premium as premium4 } from "./closing";
import {
  memo,
  useEffect,
  useMemo,
  useId,
  useRef,
  useState,
  type ReactNode,
} from "react";
import { z } from "zod";
import { Modal } from "./account";
import {
  publicMarket,
  fund,
  decimal,
  message,
  money,
  pct,
  request,
  time,
  priceDay,
  quoteNote,
  purchaseState,
  marketState,
  type Fund,
} from "./api";
export { time } from "./api";
const n = z.number().nullish();
const holding = z.object({
  code: z.string(),
  name: z.string(),
  pct: n,
  weight: n,
  ratio: n,
  change_pct: n,
});
const detail = fund.extend({
  profit_premium_rate: n,
  purchase_limit: n,
  purchase_fee_rate: n,
  redemption_fee_rate: n,
  redeem_status: z.string().nullish(),
  report_date: z.string().nullish(),
  holding_quarter: z.string().nullish(),
  holdings: z.array(holding).nullish().catch(undefined),
});
const points = z.array(
  z
    .object({
      date: z.string().date(),
      price: n,
      nav: n,
      nav_date: z.string().date().nullish(),
      est_nav_time: z.string().nullish(),
      est_nav: n,
      premium_rate: n,
      on_exchange_shares: n,
    })
    .transform((d) => ({
      ...d,
      est_nav:
        d.est_nav_time &&
        /(Z|[+-]\d\d:\d\d)$/.test(d.est_nav_time) &&
        Number.isFinite(Date.parse(d.est_nav_time)) &&
        d.est_nav != null &&
        d.est_nav > 0
          ? d.est_nav
          : null,
    })),
);
const groups = ["价格与净值", "折溢价", "场内份额"] as const;
type Group = (typeof groups)[number];
type Row = z.infer<typeof points>[number];
const lines = {
  price: ["场内收盘", "var(--blue)"],
  nav: ["确认净值", "var(--green)"],
  est_nav: ["估算净值", "var(--gold)"],
  premium_rate: ["折溢价", "var(--blue)"],
  on_exchange_shares: ["场内份额", "var(--blue)"],
} as const;
type Metric = keyof typeof lines;
function display(row: Row, key: Metric) {
  return key === "premium_rate"
    ? pct(row[key])
    : decimal(
        row[key],
        key === "price" ? 3 : key === "on_exchange_shares" ? 2 : 4,
      );
}
function Plot({
  data,
  group,
  est,
}: {
  data: Row[];
  group: Group;
  est: boolean;
}) {
  const [index, select] = useState(data.length - 1);
  const ref = useRef<HTMLDivElement>(null);
  const [size, resize] = useState({ width: 640, height: 200 });
  useEffect(() => {
    const watch = new ResizeObserver(([entry]) => {
      if (entry && entry.contentRect.width)
        resize({
          width: entry.contentRect.width,
          height: entry.contentRect.height,
        });
    });
    watch.observe(ref.current!);
    return () => watch.disconnect();
  }, []);
  const row = data[index]!;
  const gradientId = useId();
  // Dragging the cursor should only update the reading and marker, not rebuild every path.
  const { keys, unit, range, left, width, x, y, paths, grid, hasData } =
    useMemo(() => {
      const keys: Metric[] =
        group === "价格与净值"
          ? est
            ? ["price", "nav", "est_nav"]
            : ["price", "nav"]
          : group === "折溢价"
            ? ["premium_rate"]
            : ["on_exchange_shares"];
      const unit =
        group === "价格与净值" ? "元" : group === "折溢价" ? "%" : "万份";
      const series = data.flatMap((d) => keys.flatMap((k) => d[k] ?? []));
      const bounds = group === "折溢价" ? [0, ...series] : series;
      const low = bounds.length ? Math.min(...bounds) : 0,
        high = bounds.length ? Math.max(...bounds) : 0;
      const prices = data.flatMap((d) => d.price ?? []);
      const range =
        prices.length && group === "价格与净值"
          ? decimal(Math.min(...prices), 3) +
            " ~ " +
            decimal(Math.max(...prices), 3) +
            " 元"
          : "";
      const { width: w, height: h } = size;
      // Snap the domain outwards to readable multiples without hiding extremes.
      const precision = unit === "元" ? 0.0001 : 0.01;
      const target = Math.max(precision, (high - low) / (h >= 300 ? 6 : 4));
      const magnitude = 10 ** Math.floor(Math.log10(target));
      const multiples =
        magnitude >= precision * 100
          ? [1, 1.25, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10]
          : [1, 2, 3, 4, 5, 6, 8, 10];
      const step =
        magnitude * (multiples.find((n) => n * magnitude >= target) ?? 10);
      const first = Math.floor(low / step + 1e-9);
      const last = Math.ceil(high / step - 1e-9);
      const padding = Math.max(0, Math.ceil((3 - (last - first)) / 2));
      const bottom = first - padding;
      const top = last + padding;
      const ticks = Array.from(
        { length: top - bottom + 1 },
        (_, i) => (top - i) * step,
      );
      const tick = (v: number) => {
        if (
          unit === "万份" &&
          Math.max(Math.abs(high), Math.abs(low)) >= 10000 &&
          step >= 100 &&
          Number.isInteger(step / 100)
        )
          return (
            decimal(v / 10000, Number.isInteger(step / 10000) ? 0 : 2) + "亿份"
          );
        const digits = Number.isInteger(step)
          ? 0
          : Number.isInteger(step * 100)
            ? 2
            : Number.isInteger(step * 1000)
              ? 3
              : 4;
        return decimal(v, digits) + (unit === "%" ? "%" : "");
      };
      const left = Math.min(
        w * 0.43,
        Math.max(...ticks.map((v) => tick(v).length)) * 7.5 + 12,
      );
      const width = Math.max(1, w - left - 10);
      const x = (i: number) =>
        left + width * (data.length === 1 ? 0.5 : i / (data.length - 1));
      const y = (v: number) =>
        14 + ((h - 46) * (top - v / step)) / (top - bottom);
      const hasData = series.length > 0;
      const dateIntervals = Math.min(6, Math.max(1, Math.floor(width / 84)));
      // Only the signed spread has a meaningful zero baseline. Close each
      // continuous segment independently so missing days remain blank.
      const fills: string[] = [];
      if (group === "折溢价" && low !== high && series.length > 1) {
        let start = 0;
        let segment = "";
        data.forEach(({ premium_rate: v }, i) => {
          if (v == null) return;
          if (!segment) {
            start = i;
            segment = "M" + x(i) + " " + y(0);
          }
          segment += " L" + x(i) + " " + y(v);
          if (data[i + 1]?.premium_rate == null) {
            if (i > start)
              fills.push(segment + " L" + x(i) + " " + y(0) + " Z");
            segment = "";
          }
        });
      }
      const paths =
        hasData &&
        keys.map((k) => (
          <g key={k} data-series={k}>
            <path
              fill="none"
              stroke={lines[k][1]}
              strokeWidth={k === "price" || keys.length === 1 ? 2.25 : 1.85}
              strokeLinecap="round"
              strokeLinejoin="round"
              strokeDasharray={k === "est_nav" ? "5 4" : undefined}
              d={data
                .map((r, i) =>
                  r[k] == null
                    ? ""
                    : (data[i - 1]?.[k] == null ? "M" : "L") +
                      x(i) +
                      " " +
                      y(r[k]),
                )
                .join(" ")}
            />
            {data.map(
              (r, i) =>
                r[k] != null &&
                ((data.length <= 45 && width / (data.length - 1) >= 14) ||
                  (data[i - 1]?.[k] == null && data[i + 1]?.[k] == null)) && (
                  <circle
                    key={i}
                    cx={x(i)}
                    cy={y(r[k])}
                    r={2.3}
                    stroke="var(--surface)"
                    strokeWidth={0.85}
                    fill={lines[k][1]}
                  />
                ),
            )}
          </g>
        ));
      const grid = hasData && (
        <>
          {fills.length > 0 && (
            <>
              <defs>
                <linearGradient
                  id={gradientId}
                  gradientUnits="userSpaceOnUse"
                  x1="0"
                  x2="0"
                  y1={14}
                  y2={h - 32}
                >
                  <stop
                    stopColor="var(--blue)"
                    stopOpacity={top === 0 ? 0.025 : 0.16}
                  />
                  <stop
                    offset={top / (top - bottom)}
                    stopColor="var(--blue)"
                    stopOpacity={0.025}
                  />
                  <stop
                    offset="1"
                    stopColor="var(--blue)"
                    stopOpacity={bottom === 0 ? 0.025 : 0.16}
                  />
                </linearGradient>
              </defs>
              <path
                d={fills.join(" ")}
                fill={"url(#" + gradientId + ")"}
                stroke="none"
              />
            </>
          )}
          {ticks.map((v, i) => {
            const zero = v === 0 && unit === "%";
            return (
              <g key={i}>
                <line
                  x1={left}
                  x2={left + width}
                  y1={y(v)}
                  y2={y(v)}
                  stroke={zero ? "var(--muted)" : "var(--line)"}
                  strokeOpacity={zero ? 0.86 : 0.52}
                  strokeDasharray={zero ? undefined : "3 4"}
                />
                <text
                  textAnchor="end"
                  x={left - 9}
                  y={y(v) + 4}
                  fontWeight={zero ? 650 : 400}
                >
                  {tick(v)}
                </text>
              </g>
            );
          })}
          {[
            ...new Set(
              Array.from({ length: dateIntervals + 1 }, (_, i) =>
                Math.round((i * (data.length - 1)) / dateIntervals),
              ),
            ),
          ].map((i) => (
            <text
              key={i}
              textAnchor={
                data.length === 1
                  ? "middle"
                  : i === 0
                    ? "start"
                    : i === data.length - 1
                      ? "end"
                      : "middle"
              }
              x={x(i)}
              y={h - 7}
            >
              {data[i]!.date.slice(5)}
            </text>
          ))}
        </>
      );
      return { keys, unit, range, left, width, x, y, paths, grid, hasData };
    }, [data, group, est, size, gradientId]);
  const selectAt = (e: React.PointerEvent<HTMLDivElement>) => {
    const fraction =
      (e.clientX - e.currentTarget.getBoundingClientRect().left - left) / width;
    select(Math.round(Math.min(1, Math.max(0, fraction)) * (data.length - 1)));
  };
  const reading =
    row.date +
    "，" +
    keys.map((k) => lines[k][0] + display(row, k)).join("，") +
    (unit === "%" ? "" : unit);
  return (
    <figure>
      <div className="reading">
        <strong>{row.date}</strong>
        {keys.map((k) => (
          <span key={k} style={{ color: lines[k][1] }}>
            <span aria-hidden="true">{k === "est_nav" ? "┄ " : "━ "}</span>
            {lines[k][0]} <b>{display(row, k)}</b>
          </span>
        ))}
        <small>单位 · {unit}</small>
      </div>
      {group === "价格与净值" && (
        <small>
          净值日期 {row.nav_date ?? "未知"}
          {est &&
            " · 估算 " +
              (row.est_nav == null ? "暂无" : time(row.est_nav_time))}
        </small>
      )}
      <div
        ref={ref}
        className="plot"
        hidden={!hasData}
        onPointerDown={(e) => {
          e.currentTarget.setPointerCapture(e.pointerId);
          selectAt(e);
        }}
        onPointerMove={selectAt}
      >
        {hasData && (
          <svg
            role="img"
            aria-label={
              range
                ? "价格范围 " + range.replace(" ~ ", " 至 ")
                : group + "走势（" + unit + "）"
            }
          >
            {grid}
            <line
              x1={x(index)}
              x2={x(index)}
              y1={6}
              y2={size.height - 24}
              stroke="var(--ink)"
              strokeOpacity={0.64}
              strokeWidth={1.2}
              strokeDasharray="4 3"
            />
            {paths}
            {keys.map(
              (k) =>
                row[k] != null && (
                  <g
                    key={k}
                    transform={"translate(" + x(index) + " " + y(row[k]) + ")"}
                    fill={lines[k][1]}
                  >
                    <circle r={8.5} fillOpacity={0.18} />
                    <circle r={5} stroke="var(--surface)" strokeWidth={2} />
                    <circle r={1.8} fill="var(--surface)" />
                  </g>
                ),
            )}
          </svg>
        )}
      </div>
      {!hasData ? (
        <p role="status">此范围暂无{group}数据</p>
      ) : (
        data.length > 1 && (
          <div className="line plotStep" style={{ flexWrap: "nowrap" }}>
            <button
              title="前一个交易日"
              disabled={!index}
              onClick={() => select(index - 1)}
            >
              上一日
            </button>
            <input
              style={{ flex: 1, minWidth: 0, minHeight: 40 }}
              type="range"
              aria-label="逐日读数"
              aria-valuetext={reading}
              min={0}
              max={data.length - 1}
              value={index}
              onChange={(e) => select(+e.target.value)}
            />
            <button
              title="后一个交易日"
              disabled={index === data.length - 1}
              onClick={() => select(index + 1)}
            >
              下一日
            </button>
          </div>
        )
      )}
      <figcaption className="line">
        {data[0]!.date} — {data.at(-1)!.date}
        {range && <span>收盘 {range}</span>}
      </figcaption>
    </figure>
  );
}
const History = memo(function History({ data }: { data: Row[] }) {
  const [open, setOpen] = useState(false);
  const [page, setPage] = useState(0);
  const count = 30,
    end = data.length - page * count;
  return (
    <details
      onToggle={(e) => {
        setOpen(e.currentTarget.open);
        setPage(0);
      }}
    >
      <summary>查看每日价格与净值</summary>
      {open && (
        <>
          <div
            className="history"
            key={page}
            tabIndex={0}
            role="region"
            aria-label="历史日线明细"
          >
            <table>
              <thead>
                <tr>
                  {[
                    "交易日",
                    "收盘（元）",
                    "确认（元）",
                    "净值日期",
                    ...(publicMarket ? [] : ["估算（元）", "估算时点（北京）"]),
                    "折溢价",
                    "场内份额（万份）",
                  ].map((h) => (
                    <th scope="col" key={h}>
                      {h}
                    </th>
                  ))}
                </tr>
              </thead>
              <tbody>
                {data
                  .slice(Math.max(0, end - count), end)
                  .reverse()
                  .map((p) => (
                    <tr key={p.date}>
                      <th scope="row">{p.date}</th>
                      <td>{display(p, "price")}</td>
                      <td>{display(p, "nav")}</td>
                      <td>{p.nav_date ?? "—"}</td>
                      {!publicMarket && (
                        <>
                          <td>{display(p, "est_nav")}</td>
                          <td>
                            {p.est_nav == null ? "—" : time(p.est_nav_time)}
                          </td>
                        </>
                      )}
                      <td>{pct(p.premium_rate)}</td>
                      <td>{display(p, "on_exchange_shares")}</td>
                    </tr>
                  ))}
              </tbody>
            </table>
          </div>
          {data.length > count && (
            <div className="line">
              <button disabled={!page} onClick={() => setPage(page - 1)}>
                较新记录
              </button>
              <span role="status">
                {page + 1} / {Math.ceil(data.length / count)} 页
              </span>
              <button disabled={end <= count} onClick={() => setPage(page + 1)}>
                较早记录
              </button>
            </div>
          )}
        </>
      )}
    </details>
  );
});
const Chart = memo(function Chart({ code }: { code: string }) {
  const [days, set] = useState(30),
    [attempt, retry] = useState(0),
    [group, choose] = useState<Group>(groups[0]),
    [est, toggle] = useState(false),
    [zoom, expand] = useState(false);
  const [data, update] = useState<Row[]>([]),
    [error, fail] = useState("");
  const section = useRef<HTMLElement>(null);
  useEffect(() => {
    const c = new AbortController();
    update([]);
    fail("加载中…");
    request("funds/" + code + "/chart?days=" + days, { signal: c.signal })
      .then((r) => {
        if (c.signal.aborted) return;
        const parsed = points
          .max(days)
          .parse(r.data)
          .sort((a, b) => a.date.localeCompare(b.date));
        if (parsed.some((d, i) => parsed[i - 1]?.date === d.date))
          throw new Error("日线日期重复");
        update(parsed);
        fail("暂无日线");
      })
      .catch((e) => {
        if (!c.signal.aborted) fail(message(e));
      });
    return () => c.abort();
  }, [code, days, attempt]);
  return (
    <section
      tabIndex={-1}
      ref={section}
      className={"trend" + (zoom ? " expanded" : "")}
      aria-label="历史走势"
    >
      <div className="line">
        <h3>历史走势</h3>
        <select
          aria-label="日线范围"
          value={days}
          onChange={(e) => set(+e.target.value)}
        >
          {[30, 90, 180, 365].map((d) => (
            <option key={d} value={d}>
              近 {d} 个交易日
            </option>
          ))}
        </select>
        <button
          aria-expanded={zoom}
          onClick={() => {
            expand(!zoom);
            requestAnimationFrame(() =>
              section.current?.scrollIntoView({ block: "start" }),
            );
          }}
        >
          {zoom ? "还原" : "放大"}
        </button>
      </div>
      <div className="plotModes" role="group" aria-label="图表指标">
        {groups.map((k) => (
          <button key={k} aria-pressed={group === k} onClick={() => choose(k)}>
            {k}
          </button>
        ))}
        {!publicMarket && group === groups[0] && (
          <label>
            <input
              type="checkbox"
              checked={est}
              onChange={(e) => toggle(e.target.checked)}
            />
            显示估算
          </label>
        )}
      </div>
      {data.length ? (
        <>
          <Plot data={data} group={group} est={est} />
          {est &&
            group === groups[0] &&
            !data.some((d) => d.est_nav != null) && (
              <p role="status">所选范围没有带时点的估算记录</p>
            )}
          <History data={data} />
        </>
      ) : (
        <p role="status">
          {error}{" "}
          {error !== "加载中…" && (
            <button onClick={() => retry((v) => v + 1)}>重新获取日线</button>
          )}
        </p>
      )}
    </section>
  );
});
type ProfitProps = { f: z.infer<typeof detail>; estimated: boolean };
function Profit(props: ProfitProps) {
  const [opened, mount] = useState(false);
  return (
    <details
      className="profit"
      onToggle={(e) => {
        if (e.currentTarget.open) mount(true);
      }}
    >
      <summary>套利测算 · {props.estimated ? "估算" : "确认"}净值</summary>
      {opened && <Calculator {...props} />}
    </details>
  );
}
function Calculator({ f, estimated }: ProfitProps) {
  const [cap, setCap] = useState("1000"),
    [rate, setRate] = useState("1.5"),
    [min, setMin] = useState("5");

  const [result, save] = useState(""),
    [busy, wait] = useState(false);
  const [source, setSource] = useState<{
    premium: number;
    fee: number;
    limit?: number | null;
  }>();
  const costs = { capital: cap, commission: rate, minimum: min };
  const issues = costErrors(costs);
  const invalid = issues.capital || issues.commission || issues.minimum;
  const pending = useRef<AbortController | null>(null);
  useEffect(() => () => pending.current?.abort(), []);
  const defaults =
    !invalid && !estimated && +cap === 1000 && +rate === 1.5 && +min === 5;
  const legacy = !estimated && !Object.hasOwn(f, "profit_premium_rate");
  const [changed, markChanged] = useState(false);
  const exact = legacy ? source : undefined;
  const premium = estimated
    ? f.price != null && f.price > 0 && f.est_nav != null && f.est_nav > 0
      ? premium4(f.price, f.est_nav)
      : null
    : (exact?.premium ?? f.profit_premium_rate);
  const buy = premium != null && premium > 0;
  const fee = exact?.fee ?? (buy ? f.purchase_fee_rate : f.redemption_fee_rate);
  const needSource = legacy && !source;
  const unavailable = !estimated && !legacy && f.profit_premium_rate == null;
  const local = computeProfit(
    {
      premium,
      fee,
      limit: exact ? exact.limit : f.purchase_limit,
      halted: f.is_suspended,
      blocked: buy
        ? f.can_purchase === false ||
          ["暂停申购", "suspended"].includes(f.purchase_status ?? "")
        : ["暂停赎回", "suspended"].includes(f.redeem_status ?? ""),
    },
    costs,
  );
  async function calculate() {
    if (busy || invalid) return;
    const controller = new AbortController();
    pending.current = controller;
    const { signal } = controller;
    wait(true);
    save("");
    try {
      // The optional reference quote uses fixed zero commissions. Never send the user's costs.
      const { data } = await request(
        "funds/" +
          f.code +
          "/profit" +
          (defaults ? "" : "?commission_min=0&commission_rate=0"),
        { signal },
      );
      if (signal.aborted) return;
      const metric = z
        .object({
          code: z.literal(f.code),
          trade_date: z.string().nullish(),
          nav_date: z.string().nullish(),
          price: n,
          nav: n,
          capital: z.number(),
          amount: z.number(),
          rate: z.number(),
          available: z.boolean(),
          reason: z.string().nullish(),
          breakdown: z
            .object({
              premium_rate: n,
              discount_rate: n,
              purchase_fee_rate: n,
              redemption_fee_rate: n,
              purchase_limit: n,
            })
            .nullish(),
        })
        .parse(data);
      const b = metric.breakdown;
      const mismatch = () => {
        setSource(undefined);
        markChanged(true);
      };
      const changedDay =
        metric.trade_date != null && metric.trade_date !== f.trade_date;
      if (
        changedDay ||
        (metric.nav_date != null && metric.nav_date !== f.nav_date) ||
        (metric.price != null && metric.price !== f.price) ||
        (metric.nav != null && metric.nav !== f.nav)
      )
        return mismatch();
      // Older profit responses omit their as-of date. Recheck the public detail before accepting the quote.
      if (!metric.trade_date) {
        const now = detail.parse(
          (await request("funds/" + f.code, { signal })).data,
        );
        if (signal.aborted) return;
        const fields = [
          "code",
          "trade_date",
          "nav_date",
          "nav",
          "price",
          "profit_premium_rate",
          "premium_rate",
          "purchase_fee_rate",
          "redemption_fee_rate",
          "purchase_status",
          "redeem_status",
          "purchase_limit",
          "is_suspended",
          "can_purchase",
        ] as const;
        if (fields.some((k) => now[k] !== f[k])) return mismatch();
      }
      if (!metric.available) {
        setSource(undefined);
        save(metric.reason || "当前条件不支持测算");
        return;
      }
      const rate4 =
        b?.premium_rate ?? (b?.discount_rate == null ? null : -b.discount_rate);
      if (
        rate4 == null ||
        rate4 === 0 ||
        (b?.premium_rate != null && b.discount_rate != null) ||
        (b?.premium_rate ?? 0) < 0 ||
        (b?.discount_rate ?? 0) < 0
      )
        return mismatch();
      const fee4 = rate4 > 0 ? b?.purchase_fee_rate : b?.redemption_fee_rate;
      const detailFee = rate4 > 0 ? f.purchase_fee_rate : f.redemption_fee_rate;
      if (
        (premium != null && rate4 !== premium) ||
        (legacy &&
          f.premium_rate != null &&
          Math.abs(rate4 - f.premium_rate) > 0.005000001) ||
        fee4 == null ||
        fee4 < 0 ||
        (detailFee != null && fee4 !== detailFee) ||
        (rate4 > 0 &&
          (b?.purchase_limit ?? null) !== (f.purchase_limit ?? null))
      )
        return mismatch();
      if (legacy)
        setSource({ premium: rate4, fee: fee4, limit: b?.purchase_limit });
      else if (
        !local.available ||
        local.capital !== metric.capital ||
        local.amount !== metric.amount ||
        local.rate !== metric.rate
      )
        return mismatch();
      save(
        defaults
          ? quoteResult({ ...metric, available: true })
          : "无法获取精确计算依据",
      );
    } catch (e) {
      if (!signal.aborted) save(message(e));
    } finally {
      if (!signal.aborted) wait(false);
    }
  }
  return (
    <>
      <form
        noValidate
        onSubmit={(e) => {
          e.preventDefault();
          if (!changed && !unavailable && (defaults || needSource))
            void calculate();
        }}
      >
        <div className="inputs" onChange={() => save("")}>
          <fieldset disabled={busy} style={{ display: "contents" }}>
            <label>
              本金（元）
              <input
                type="number"
                min="0.01"
                step="0.01"
                inputMode="decimal"
                aria-invalid={!!issues.capital}
                aria-describedby={issues.capital ? "cost-cap" : undefined}
                value={cap}
                onChange={(e) => setCap(e.target.value)}
              />
            </label>
            <label>
              佣金（万分）
              <input
                type="number"
                min="0"
                step="any"
                inputMode="decimal"
                aria-invalid={!!issues.commission}
                aria-describedby={issues.commission ? "cost-rate" : undefined}
                value={rate}
                onChange={(e) => setRate(e.target.value)}
              />
            </label>
            <label>
              最低佣金（元）
              <input
                type="number"
                min="0"
                step="any"
                inputMode="decimal"
                aria-invalid={!!issues.minimum}
                aria-describedby={issues.minimum ? "cost-min" : undefined}
                value={min}
                onChange={(e) => setMin(e.target.value)}
              />
            </label>
          </fieldset>
        </div>

        {invalid ? (
          <div role="status">
            {issues.capital && <p id="cost-cap">{issues.capital}</p>}
            {issues.commission && <p id="cost-rate">{issues.commission}</p>}
            {issues.minimum && <p id="cost-min">{issues.minimum}</p>}
          </div>
        ) : changed ? (
          <p role="alert">交易日或测算依据已变化，请关闭后重新获取详情。</p>
        ) : unavailable ? (
          <p role="status">缺少有效确认折溢价，暂不能测算。</p>
        ) : defaults || needSource ? (
          <>
            <button className="primary" type="submit" disabled={busy}>
              {busy
                ? "核对测算依据中…"
                : defaults
                  ? "按确认净值测算"
                  : "获取确认测算依据"}
            </button>
            <p role="status">
              {result || (!defaults ? quoteResult(local) : "")}
            </p>
          </>
        ) : (
          <p role="status">
            {local.available ? (estimated ? "估算净值 · " : "本机测算 · ") : ""}
            {quoteResult(local)}
          </p>
        )}
      </form>
      {(cap !== "1000" || rate !== "1.5" || min !== "5") &&
        !unavailable &&
        !changed && (
          <button
            type="button"
            disabled={busy}
            onClick={() => {
              setCap("1000");
              setRate("1.5");
              setMin("5");
              save("");
            }}
          >
            恢复默认成本
          </button>
        )}
      <small>
        {!changed && premium != null
          ? "测算折溢价 " + decimal(premium, 4) + "% · "
          : ""}
        {premium != null && fee != null
          ? (buy ? "申购费率 " : "赎回费率 ") + decimal(fee, 4) + "%。"
          : ""}
        默认确认结果来自服务端。自定义成本仅在本机计算。金额保留到分，恰好半分取偶数。
      </small>
      <small>
        本金 ×（绝对折溢价率 −{" "}
        {premium == null ? "对应" : buy ? "申购" : "赎回"}费率）−
        单边佣金。申购按已知限额封顶，未计滑点及到账期间波动。
      </small>
    </>
  );
}
function feeLabel(value?: number | null) {
  return value == null || value < 0 ? "—" : decimal(value, 4) + "%";
}
type DetailProps = {
  revision?: number;
  baseline?: string | null;
  listWarning?: string;
  row: Fund;
  close: () => void;
  star: ReactNode;
  estimated: boolean;
};
export function Detail(props: DetailProps) {
  return <FundDetail key={props.row.code} {...props} />;
}
function FundDetail({
  row,
  close,
  star,
  estimated,
  revision,
  baseline,
  listWarning,
}: DetailProps) {
  const [attempt, retry] = useState(0);
  const shortcuts = useRef<HTMLDivElement>(null);
  function jump(selector: string) {
    const target = shortcuts.current
      ?.closest("dialog")
      ?.querySelector<HTMLElement>(selector);
    if (!target) return;
    if (target instanceof HTMLDetailsElement) {
      target.open = true;
      target.querySelector("summary")?.focus({ preventScroll: true });
    } else target.focus({ preventScroll: true });
    target.scrollIntoView({ block: "start" });
  }
  const [response, set] = useState<
      z.infer<typeof detail> & { revision?: number }
    >(),
    [error, fail] = useState("");
  useEffect(() => {
    const c = new AbortController();
    if (publicMarket) {
      set(undefined);
      fail("");
    }
    request("funds/" + row.code, { signal: c.signal })
      .then((r) => {
        const item = detail.parse(r.data);
        if (item.code !== row.code) throw new Error();
        if (c.signal.aborted) return;
        set({ ...item, revision });
        if (
          !publicMarket &&
          item.est_nav == null &&
          item.report_date &&
          !/QDII/i.test(item.fund_type ?? "")
        )
          request("funds/" + row.code + "/est_nav", { signal: c.signal })
            .then((r) => {
              const slice = z
                .object({
                  code: z.literal(row.code),
                  est_nav: z.number().positive(),
                  est_nav_time: z.string(),
                })
                .safeParse(r.data);
              if (slice.success && !c.signal.aborted)
                set({
                  ...item,
                  est_nav: slice.data.est_nav,
                  est_nav_time: slice.data.est_nav_time,
                });
            })
            .catch(() => {
              /* Keep snapshot fields unavailable if no intraday slice exists. */
            });
      })
      .catch((e) => {
        if (!c.signal.aborted) fail(message(e));
      });
    return () => c.abort();
  }, [row.code, attempt, revision]);
  const info = response?.revision === revision ? response : undefined;
  const mismatch =
    publicMarket &&
    !row.quote_issue &&
    !listWarning &&
    info &&
    (priceDay(info) !== priceDay(row) ||
      (info.price_time &&
        row.price_time &&
        Date.parse(info.price_time) < Date.parse(row.price_time)) ||
      info.price !== row.price ||
      info.nav !== row.nav ||
      info.nav_date !== row.nav_date ||
      info.premium_rate !== row.premium_rate);
  // Detail has no shared batch id. Only use it for auxiliary fields.
  const f = publicMarket ? row : (info ?? row);
  const unavailable =
    publicMarket && (listWarning || f.quote_issue || f.is_suspended);
  const note =
    publicMarket &&
    (quoteNote(row) ||
      quoteNote(f) ||
      (baseline && priceDay(f) !== baseline ? "非当期价格" : ""));
  return (
    <Modal title={f.name} close={close}>
      <div className="line">
        <span>
          {f.market} {f.code} · {f.fund_type || "基金"}
        </span>
        {star}
      </div>
      <div
        className="line detailJump"
        ref={shortcuts}
        role="group"
        aria-label="详情快捷入口"
      >
        <button onClick={() => jump(".trend")}>看走势</button>
        {!publicMarket && (
          <button disabled={!info} onClick={() => jump(".profit")}>
            算收益
          </button>
        )}
        <button disabled={!info} onClick={() => jump(".holdingList")}>
          看持仓
        </button>
      </div>
      {!info && !error && (
        <small role="status">正在更新详情，暂显示列表快照</small>
      )}
      {listWarning && <p role="alert">{listWarning}，请核对行情日期。</p>}
      {note && <p role="status">{note} · 请分别核对价格日与净值日</p>}
      {mismatch && (
        <p role="alert">
          详情与列表报价不一致，价格与净值暂按列表显示。请刷新行情核对。
        </p>
      )}
      {error && (
        <p role="alert">
          {error}，仅显示列表快照。{" "}
          <button
            onClick={() => {
              fail("");
              retry((v) => v + 1);
            }}
          >
            重试详情
          </button>
        </p>
      )}
      <dl>
        {Object.entries({
          场内价: decimal(f.price, 3),
          [publicMarket ? "价格日" : "交易日"]: publicMarket
            ? (priceDay(f) ?? "未知")
            : f.trade_date,
          ...(publicMarket && {
            场内状态: marketState(f),
            报价时间: time(f.price_time),
          }),
          确认净值: decimal(f.nav, 4),
          净值日期: f.nav_date,
          ...(publicMarket &&
            info?.latest_nav_date &&
            info.latest_nav != null && {
              最新披露净值: decimal(info.latest_nav, 4),
              最新净值日: info.latest_nav_date,
            }),
          确认折溢价: pct(unavailable ? null : f.premium_rate),
          三日均溢价: pct(unavailable ? null : f.avg_premium_3d),
          ...(!publicMarket && {
            估算净值: decimal(f.est_nav, 4),
            估算时点: time(f.est_nav_time),
          }),
          持仓报告日: info?.report_date ?? "未知，仅供参考",
          ...(!publicMarket && { 估算折溢价: pct(f.est_premium_rate) }),
          成交额: money(f.amount),
          申购: publicMarket
            ? purchaseState(f)
            : f.purchase_status === "open"
              ? "开放申购"
              : f.purchase_status === "restricted"
                ? "限额申购"
                : f.purchase_status === "suspended" || f.can_purchase === false
                  ? "暂停申购"
                  : f.purchase_status,
          赎回: publicMarket
            ? info?.can_redeem === false || info?.redeem_status === "suspended"
              ? "暂停赎回"
              : info?.redeem_status === "restricted"
                ? "限额赎回"
                : info?.can_redeem === true && info.redeem_status === "open"
                  ? "开放赎回"
                  : "赎回状态未知"
            : info?.redeem_status === "open"
              ? "开放赎回"
              : info?.redeem_status === "suspended"
                ? "暂停赎回"
                : info?.redeem_status,
          申购上限: money(info?.purchase_limit),
          申购费率: feeLabel(info?.purchase_fee_rate),
          赎回费率: feeLabel(info?.redemption_fee_rate),
        }).map(([k, v]) => (
          <div key={k}>
            <dt>{k}</dt>
            <dd>{v ?? "—"}</dd>
          </div>
        ))}
      </dl>
      <Chart code={f.code} />
      {info && (
        <>
          {!publicMarket && <Profit f={info} estimated={estimated} />}
          <Holdings info={info} />
        </>
      )}
      {publicMarket ? (
        <small>
          公开行情无法核验完整费率和测算时点，暂不提供收益测算。
          <a href="/classic" rel="noreferrer">
            打开旧版
          </a>
        </small>
      ) : (
        <small>估算时点按北京时间展示，缺失时不以拉取时间替代。</small>
      )}
    </Modal>
  );
}

function Holdings({ info }: { info: z.infer<typeof detail> }) {
  const [attempt, retry] = useState(0);
  const [loaded, set] = useState(false),
    [data, assign] = useState<z.infer<typeof schema>>(),
    [error, say] = useState("");
  const schema = z.object({
    code: z.literal(info.code),
    quarter: z.string().nullish(),
    report_date: z.string().nullish(),
    no_holdings_reason: z.string().nullish(),
    holdings: z.array(holding),
  });
  useEffect(() => {
    if (!loaded || data) return;
    say("");
    const controller = new AbortController();
    request("funds/" + info.code + "/holdings", { signal: controller.signal })
      .then((r) => {
        if (!controller.signal.aborted) assign(schema.parse(r.data));
      })
      .catch((e) => {
        if (!controller.signal.aborted) say(message(e));
      });
    return () => controller.abort();
  }, [loaded, info.code, attempt, data]);
  const items = data?.holdings ?? info.holdings;
  return (
    <details
      className="holdingList"
      onToggle={(e) => set(e.currentTarget.open)}
    >
      <summary>
        重仓明细{" "}
        {(data ? data.quarter : info.holding_quarter) ??
          (publicMarket ? "报告期未知" : "")}
      </summary>
      {loaded && (
        <>
          {(data?.report_date || (!data && info.report_date)) && (
            <small>报告日 {data?.report_date ?? info.report_date}</small>
          )}
          {error && !data && (
            <p role="alert">
              {error}
              {items?.length ? "，仅显示详情快照" : ""}{" "}
              <button onClick={() => retry((i) => i + 1)}>重试持仓</button>
            </p>
          )}
          {data?.no_holdings_reason && <p>{data.no_holdings_reason}</p>}
          {publicMarket && !!items?.length && (
            <small>
              仅列已披露的部分持仓。涨跌幅报价时点未知，不代表报告期表现。
            </small>
          )}
          {!data && !error && <p role="status">正在更新持仓…</p>}
          {items?.length ? (
            <div
              className="history"
              tabIndex={0}
              role="region"
              aria-label="重仓资产明细"
            >
              <table>
                <thead>
                  <tr>
                    <th scope="col">资产</th>
                    <th scope="col">占净值比</th>
                    <th scope="col">涨跌幅</th>
                  </tr>
                </thead>
                <tbody>
                  {items.map((h) => (
                    <tr key={h.code}>
                      <th scope="row">
                        {h.name}
                        <small>{h.code}</small>
                      </th>
                      <td>
                        {(h.pct ?? h.weight ?? h.ratio) == null
                          ? "—"
                          : decimal(h.pct ?? h.weight ?? h.ratio) + "%"}
                      </td>
                      <td>
                        {pct(
                          "change_pct" in h && typeof h.change_pct === "number"
                            ? h.change_pct
                            : null,
                        )}
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          ) : data && !data.no_holdings_reason ? (
            <p>暂无持仓数据</p>
          ) : null}
        </>
      )}
    </details>
  );
}
