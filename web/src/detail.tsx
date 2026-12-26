import { computeProfit, quoteResult } from "./profit";
import { premium as premium4 } from "./closing";
import { useEffect, useRef, useState, type ReactNode } from "react";
import { z } from "zod";
import { Modal } from "./account";
import { fund, decimal, message, money, pct, request, type Fund } from "./api";
const n = z.number().nullish();
const detail = fund.extend({
  profit_premium_rate: n,
  purchase_limit: n,
  purchase_fee_rate: n,
  redemption_fee_rate: n,
  redeem_status: z.string().nullish(),
  report_date: z.string().nullish(),
  holding_quarter: z.string().nullish(),
  holdings: z
    .array(
      z.object({ code: z.string(), name: z.string(), weight: n, ratio: n }),
    )
    .nullish()
    .catch(undefined),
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
export function time(value?: string | null) {
  if (!value) return "时点未知";
  if (!/(Z|[+-]\d\d:\d\d)$/.test(value) || !Number.isFinite(Date.parse(value)))
    return value.replace("T", " ");
  return new Date(value).toLocaleString("zh-CN", {
    timeZone: "Asia/Shanghai",
    hour12: false,
  });
}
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
  const low = Math.min(...bounds),
    high = Math.max(...bounds);
  const prices = data.flatMap((d) => d.price ?? []);
  const range =
    prices.length && group === "价格与净值"
      ? decimal(Math.min(...prices), 3) +
        " ~ " +
        decimal(Math.max(...prices), 3) +
        " 元"
      : "";
  const w = size.width,
    h = size.height,
    step = Math.max((high - low) / 4, unit === "元" ? 0.0001 : 0.01);
  const mid = (low + high) / 2;
  const tick = (v: number) => decimal(v, unit === "元" ? 4 : 2);
  const left = Math.min(
    w * 0.43,
    Math.max(tick(mid + step * 2).length, tick(mid - step * 2).length) * 7.5 +
      12,
  );
  const width = Math.max(1, w - left - 9);
  const x = (i: number) =>
    left + width * (data.length === 1 ? 0.5 : i / (data.length - 1));
  const y = (v: number) => 12 + (h - 40) * (0.5 - (v - mid) / (4 * step));
  const selectAt = (e: React.PointerEvent<HTMLDivElement>) => {
    const fraction =
      (e.clientX - e.currentTarget.getBoundingClientRect().left - left) / width;
    select(Math.round(Math.min(1, Math.max(0, fraction)) * (data.length - 1)));
  };
  const reading =
    row.date + " " + keys.map((k) => lines[k][0] + display(row, k)).join(" ");
  return (
    <figure>
      <div className="reading" aria-live="polite">
        <strong>{row.date}</strong>
        {keys.map((k) => (
          <span key={k} style={{ color: lines[k][1] }}>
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
        hidden={!series.length}
        onPointerDown={(e) => {
          e.currentTarget.setPointerCapture(e.pointerId);
          selectAt(e);
        }}
        onPointerMove={selectAt}
      >
        {series.length > 0 && (
          <svg
            role="img"
            aria-label={
              range
                ? "价格范围 " + range.replace(" ~ ", " 至 ")
                : group + "走势（" + unit + "）"
            }
          >
            {[2, 1, 0, -1, -2].map((i) => {
              const v = mid + step * i;
              return (
                <g key={i}>
                  <line
                    x1={left}
                    x2={w - 9}
                    y1={y(v)}
                    y2={y(v)}
                    stroke="var(--border)"
                  />
                  <text textAnchor="end" x={left - 7} y={y(v) + 4}>
                    {tick(v)}
                  </text>
                </g>
              );
            })}
            {unit === "%" && (
              <line
                x1={left}
                x2={w - 9}
                y1={y(0)}
                y2={y(0)}
                stroke="var(--muted)"
                strokeDasharray="3 4"
              />
            )}
            {[
              ...new Set(
                Array.from({ length: w > 490 ? 6 : 3 }, (_, i) =>
                  Math.round((i * (data.length - 1)) / (w > 490 ? 5 : 2)),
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
                y={h - 5}
              >
                {data[i]!.date.slice(5)}
              </text>
            ))}
            <line
              x1={x(index)}
              x2={x(index)}
              y1={6}
              y2={h - 24}
              stroke="var(--muted)"
              strokeDasharray="4 3"
            />
            {keys.map((k) => (
              <g key={k} data-series={k}>
                <path
                  fill="none"
                  stroke={lines[k][1]}
                  strokeWidth="2"
                  strokeLinejoin="round"
                  strokeDasharray={k === "est_nav" ? "5 3" : undefined}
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
                    (i === index ||
                      data.length <= 45 ||
                      (data[i - 1]?.[k] == null &&
                        data[i + 1]?.[k] == null)) && (
                      <circle
                        key={i}
                        cx={x(i)}
                        cy={y(r[k])}
                        r={i === index ? 4 : 2}
                        stroke={i === index ? "var(--surface)" : "none"}
                        fill={lines[k][1]}
                      />
                    ),
                )}
              </g>
            ))}
          </svg>
        )}
      </div>
      {series.length === 0 ? (
        <p role="status">此范围暂无{group}数据</p>
      ) : (
        data.length > 1 && (
          <input
            type="range"
            aria-label="逐日读数"
            aria-valuetext={reading}
            min={0}
            max={data.length - 1}
            value={index}
            onChange={(e) => select(+e.target.value)}
          />
        )
      )}
      <figcaption className="line">
        {data[0]!.date} — {data.at(-1)!.date}
        {range && <span>收盘 {range}</span>}
      </figcaption>
    </figure>
  );
}
function Chart({ code }: { code: string }) {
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
      <div className="plotModes">
        {groups.map((k) => (
          <button key={k} aria-pressed={group === k} onClick={() => choose(k)}>
            {k}
          </button>
        ))}
        {group === groups[0] && (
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
          <details>
            <summary>查看每日价格与净值</summary>
            <div
              className="history"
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
                      "估算（元）",
                      "估算时点（北京）",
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
                    .slice()
                    .reverse()
                    .map((p) => (
                      <tr key={p.date}>
                        <th scope="row">{p.date}</th>
                        <td>{display(p, "price")}</td>
                        <td>{display(p, "nav")}</td>
                        <td>{p.nav_date ?? "—"}</td>
                        <td>{display(p, "est_nav")}</td>
                        <td>
                          {p.est_nav == null ? "—" : time(p.est_nav_time)}
                        </td>
                        <td>{pct(p.premium_rate)}</td>
                        <td>{display(p, "on_exchange_shares")}</td>
                      </tr>
                    ))}
                </tbody>
              </table>
            </div>
          </details>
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
}
function Profit({
  f,
  estimated,
}: {
  f: z.infer<typeof detail>;
  estimated: boolean;
}) {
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
  const defaults =
    !estimated &&
    +cap === 1000 &&
    +rate === 1.5 &&
    +min === 5 &&
    !!cap &&
    !!rate &&
    !!min;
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
    { capital: cap, commission: rate, minimum: min },
  );
  async function calculate() {
    wait(true);
    save("");
    try {
      // The optional reference quote uses fixed zero commissions. Never send the user's costs.
      const { data } = await request(
        "funds/" +
          f.code +
          "/profit" +
          (defaults ? "" : "?commission_min=0&commission_rate=0"),
      );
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
        const now = detail.parse((await request("funds/" + f.code)).data);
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
      save(message(e));
    } finally {
      wait(false);
    }
  }
  return (
    <details className="profit">
      <summary>套利测算 · {estimated ? "估算" : "确认"}净值</summary>
      <div className="inputs" onChange={() => save("")}>
        <fieldset disabled={busy} style={{ display: "contents" }}>
          <label>
            本金（元）
            <input
              type="number"
              min="0.01"
              step="0.01"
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
              value={min}
              onChange={(e) => setMin(e.target.value)}
            />
          </label>
        </fieldset>
      </div>

      {changed ? (
        <p role="alert">交易日或测算依据已变化，请关闭后重新获取详情。</p>
      ) : unavailable ? (
        <p role="status">缺少有效确认折溢价，暂不能测算。</p>
      ) : defaults || needSource ? (
        <>
          <button className="primary" disabled={busy} onClick={calculate}>
            {defaults ? "按确认净值测算" : "获取确认测算依据"}
          </button>
          <p role="status">{result || (!defaults ? quoteResult(local) : "")}</p>
        </>
      ) : (
        <p role="status">
          {local.available ? (estimated ? "估算净值 · " : "本机测算 · ") : ""}
          {quoteResult(local)}
        </p>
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
    </details>
  );
}
export function Detail({
  row,
  close,
  star,
  estimated,
}: {
  row: Fund;
  close: () => void;
  star: ReactNode;
  estimated: boolean;
}) {
  const [info, set] = useState<z.infer<typeof detail>>(),
    [error, fail] = useState("");
  useEffect(() => {
    const c = new AbortController();
    request("funds/" + row.code, { signal: c.signal })
      .then((r) => {
        const item = detail.parse(r.data);
        if (item.code !== row.code) throw new Error();
        if (c.signal.aborted) return;
        set(item);
        if (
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
  }, [row.code]);
  const f = info ?? row;
  return (
    <Modal title={f.name} close={close}>
      <div className="line">
        <span>
          {f.market} {f.code} · {f.fund_type || "基金"}
        </span>
        {star}
      </div>
      {error && <p role="alert">{error}，仅显示列表快照</p>}
      <dl>
        {Object.entries({
          场内价: decimal(f.price, 3),
          交易日: f.trade_date,
          确认净值: decimal(f.nav, 4),
          净值日期: f.nav_date,
          确认折溢价: pct(f.premium_rate),
          三日均溢价: pct(f.avg_premium_3d),
          估算净值: decimal(f.est_nav, 4),
          估算时点: time(f.est_nav_time),
          持仓报告日: info?.report_date ?? "未知，仅供参考",
          估算折溢价: pct(f.est_premium_rate),
          成交额: money(f.amount),
          申购:
            f.purchase_status === "open"
              ? "开放申购"
              : f.purchase_status === "restricted"
                ? "限额申购"
                : f.purchase_status === "suspended" || f.can_purchase === false
                  ? "暂停申购"
                  : f.purchase_status,
          赎回:
            info?.redeem_status === "open"
              ? "开放赎回"
              : info?.redeem_status === "suspended"
                ? "暂停赎回"
                : info?.redeem_status,
          申购上限: money(info?.purchase_limit),
          "申购 / 赎回费率": [
            info?.purchase_fee_rate,
            info?.redemption_fee_rate,
          ]
            .map((x) => (x == null ? "—" : decimal(x, 4) + "%"))
            .join(" / "),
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
          <Profit f={info} estimated={estimated} />
          <Holdings info={info} />
        </>
      )}
      <small>估算时点按北京时间展示，缺失时不以拉取时间替代。</small>
    </Modal>
  );
}

function Holdings({ info }: { info: z.infer<typeof detail> }) {
  const [loaded, set] = useState(false),
    [data, assign] = useState<z.infer<typeof schema>>(),
    [error, say] = useState("");
  const schema = z.object({
    code: z.literal(info.code),
    quarter: z.string().nullish(),
    report_date: z.string().nullish(),
    no_holdings_reason: z.string().nullish(),
    holdings: z.array(
      z.object({
        name: z.string(),
        code: z.string(),
        weight: n,
        ratio: n,
        change_pct: n,
      }),
    ),
  });
  useEffect(() => {
    if (!loaded) return;
    const controller = new AbortController();
    request("funds/" + info.code + "/holdings", { signal: controller.signal })
      .then((r) => {
        if (!controller.signal.aborted) assign(schema.parse(r.data));
      })
      .catch((e) => {
        if (!controller.signal.aborted) say(message(e));
      });
    return () => controller.abort();
  }, [loaded, info.code]);
  const items = data?.holdings ?? info.holdings;
  return (
    <details onToggle={(e) => set(e.currentTarget.open)}>
      <summary>重仓明细 {data?.quarter ?? info.holding_quarter}</summary>
      {data?.report_date && <small>报告日 {data.report_date}</small>}
      {error && !data && (
        <p>
          {error}
          {items?.length ? "，仅显示详情快照" : ""}
        </p>
      )}
      {data?.no_holdings_reason && <p>{data.no_holdings_reason}</p>}
      {items?.length ? (
        <div className="history">
          <table>
            <thead>
              <tr>
                <th>资产</th>
                <th>占净值比</th>
                <th>涨跌幅</th>
              </tr>
            </thead>
            <tbody>
              {items.map((h) => (
                <tr key={h.code}>
                  <td>
                    {h.name}
                    <small>{h.code}</small>
                  </td>
                  <td>
                    {(h.weight ?? h.ratio) == null
                      ? "—"
                      : decimal(h.weight ?? h.ratio) + "%"}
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
      ) : !data && !error ? (
        <p>正在加载…</p>
      ) : null}
    </details>
  );
}
