import { useEffect, useState, type ReactNode } from "react";
import { z } from "zod";
import { Modal } from "./account";
import { fund, decimal, message, money, pct, request, type Fund } from "./api";
const n = z.number().nullish();
const detail = fund.extend({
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
  z.object({ date: z.string(), price: n, nav: n, est_nav: n, premium_rate: n }),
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
function Chart({ code }: { code: string }) {
  const [days, set] = useState(30),
    [data, update] = useState<z.infer<typeof points>>([]),
    [error, fail] = useState("");
  useEffect(() => {
    const c = new AbortController();
    update([]);
    fail("加载中…");
    request("funds/" + code + "/chart?days=" + days, { signal: c.signal })
      .then((r) => {
        if (!c.signal.aborted) {
          update(points.parse(r.data));
          fail("暂无日线");
        }
      })
      .catch((e) => {
        if (!c.signal.aborted) fail(message(e));
      });
    return () => c.abort();
  }, [days, code]);
  const prices = data.flatMap((p) => (p.price == null ? [] : [p.price]));
  const low = Math.min(...prices),
    high = Math.max(...prices);
  const xy = (i: number, v: number) => [
    (i * 400) / Math.max(1, data.length - 1),
    high === low ? 55 : 102 - (94 * (v - low)) / (high - low),
  ];
  return (
    <>
      <div className="line">
        <h3>收盘价走势</h3>
        <select
          aria-label="日线范围"
          value={days}
          onChange={(e) => set(+e.target.value)}
        >
          {[30, 90, 180, 365].map((d) => (
            <option value={d} key={d}>
              近 {d} 日
            </option>
          ))}
        </select>
      </div>
      {prices.length ? (
        <figure>
          <svg
            viewBox="-3 0 406 110"
            role="img"
            aria-label={
              "价格范围 " + decimal(low, 3) + " 至 " + decimal(high, 3) + " 元"
            }
          >
            {data.map(({ price, date }, i) => {
              if (price == null) return null;
              const [x, y] = xy(i, price),
                prev = data[i - 1]?.price;
              const [x1, y1] = xy(i - 1, prev ?? price);
              return (
                <g key={date}>
                  {prev != null && (
                    <line
                      x1={x1}
                      y1={y1}
                      x2={x}
                      y2={y}
                      stroke="currentColor"
                      strokeWidth="2"
                    />
                  )}
                  <circle cx={x} cy={y} r="2" fill="currentColor">
                    <title>
                      {date} · {decimal(price, 3)} 元
                    </title>
                  </circle>
                </g>
              );
            })}
          </svg>
          <figcaption className="line">
            {data[0]?.date} — {data.at(-1)?.date}
            <span>
              {decimal(low, 3)} ~ {decimal(high, 3)} 元
            </span>
          </figcaption>
        </figure>
      ) : (
        <p>{data.length ? "暂无价格" : error}</p>
      )}
      {data.length > 0 && (
        <details>
          <summary>查看每日价格与净值</summary>
          <div className="history">
            <table>
              <thead>
                <tr>
                  <th>日期</th>
                  <th>收盘</th>
                  <th>确认</th>
                  <th>估算</th>
                  <th>折溢价</th>
                </tr>
              </thead>
              <tbody>
                {data
                  .slice()
                  .reverse()
                  .map((p) => (
                    <tr key={p.date}>
                      <td>{p.date}</td>
                      <td>{decimal(p.price, 3)}</td>
                      <td>{decimal(p.nav, 4)}</td>
                      <td>{decimal(p.est_nav, 4)}</td>
                      <td>{pct(p.premium_rate)}</td>
                    </tr>
                  ))}
              </tbody>
            </table>
          </div>
        </details>
      )}
    </>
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
  async function calculate() {
    wait(true);
    save("");
    try {
      const { data } = await request("funds/" + f.code + "/profit");
      const metric = z
        .object({
          code: z.literal(f.code),
          capital: z.number(),
          amount: z.number(),
          rate: z.number(),
          available: z.boolean(),
          reason: z.string().nullish(),
        })
        .parse(data);
      save(
        !metric.available
          ? metric.reason || "当前条件不支持测算"
          : "本金 " +
              money(metric.capital) +
              " · 预计差额 " +
              money(metric.amount) +
              " · " +
              pct(metric.rate),
      );
    } catch (e) {
      save(message(e));
    } finally {
      wait(false);
    }
  }
  const premium = estimated ? f.est_premium_rate : f.premium_rate;
  const buy = (premium ?? 0) > 0,
    fee = buy ? f.purchase_fee_rate : f.redemption_fee_rate;
  const base = buy ? Math.min(+cap, f.purchase_limit ?? Infinity) : +cap;
  const unavailable =
    f.is_suspended ||
    (buy && (f.can_purchase === false || base <= 0)) ||
    /暂停|关闭|禁止|suspend|closed/i.test(
      (buy ? f.purchase_status : f.redeem_status) ?? "",
    );
  const valid =
    cap &&
    rate &&
    min &&
    +cap > 0 &&
    +rate >= 0 &&
    +min >= 0 &&
    premium != null &&
    fee != null &&
    fee >= 0 &&
    premium !== 0 &&
    Number.isFinite(base);
  return (
    <details>
      <summary>套利测算 · {estimated ? "估算" : "确认"}净值</summary>
      <div className="inputs" onChange={() => save("")}>
        <fieldset disabled={busy} style={{ display: "contents" }}>
          <label>
            本金（元）
            <input
              type="number"
              min="1"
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
      {!estimated &&
      !unavailable &&
      +cap === 1000 &&
      +rate === 1.5 &&
      +min === 5 ? (
        <>
          <button
            className="primary"
            disabled={busy || !cap || !min || !rate}
            onClick={calculate}
          >
            按确认净值测算
          </button>
          <p role="status">{result}</p>
          <small>
            默认参数按服务端可用行情测算，自定义输入仅在本机计算。停牌、交易受限或缺少对应费率时不测算。
          </small>
        </>
      ) : (
        <p>
          {unavailable
            ? "交易受限，暂不测算"
            : valid
              ? "本机近似测算 · 预计差额 " +
                money(
                  (base * (Math.abs(premium) - fee)) / 100 -
                    Math.max(+min, (base * +rate) / 10000),
                )
              : "缺少折溢价、费率或有效输入，无法测算"}
        </p>
      )}
      <small>
        本金 ×（绝对折溢价率 − {buy ? "申购" : "赎回"}费率）−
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
          申购: f.purchase_status ?? (f.can_purchase === false ? "暂停" : null),
          赎回: info?.redeem_status,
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
