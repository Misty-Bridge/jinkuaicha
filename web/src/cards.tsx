import { useState, type ReactNode } from "react";
import { ChevronDown, ChevronUp } from "lucide-react";
import { pct, tone, money, decimal, type Fund, cross } from "./api";
import { labels, type Column } from "./columns";
import { time } from "./detail";
export function metric(f: Fund, c: Column, estimated: boolean) {
  switch (c) {
    case "close":
      return (
        <>
          {decimal(f.price, 3)}
          <small>{f.trade_date || "—"}</small>
        </>
      );
    case "nav":
      return (
        <>
          {decimal(estimated ? f.est_nav : f.nav, 4)}
          <small>{estimated ? time(f.est_nav_time) : f.nav_date || "—"}</small>
        </>
      );
    case "other_nav":
      return (
        <>
          {decimal(estimated ? f.nav : f.est_nav, 4)}
          <small>{estimated ? f.nav_date || "—" : time(f.est_nav_time)}</small>
        </>
      );
    case "other_rate": {
      const n = estimated ? f.premium_rate : f.est_premium_rate;
      return <span className={tone(n)}>{pct(n)}</span>;
    }
    case "is_suspended":
      return f.is_suspended == null ? "—" : f.is_suspended ? "停牌" : "未停牌";
    case "aum":
      return decimal(f.aum);
    case "on_exchange_shares":
      return decimal(f.on_exchange_shares);
    case "market":
      return f.market || "—";
    case "fund_type":
      return f.fund_type || "—";
    case "est_time":
      return time(f.est_nav_time);
    case "nav_date":
      return f.nav_date || "—";
    case "data_date":
      return f.trade_date || "—";
    case "change_amount":
      return (
        <span className={tone(f.change_amount)}>
          {decimal(f.change_amount, 4)}
        </span>
      );
    case "change_pct":
      return <span className={tone(f.change_pct)}>{pct(f.change_pct)}</span>;
    case "turnover_rate":
      return f.turnover_rate == null ? "—" : decimal(f.turnover_rate) + "%";
    case "amount":
      return money(f.amount);
    case "volume":
      return decimal(f.volume, 0);
    case "purchase_status":
      return (
        (
          {
            open: "开放申购",
            restricted: "限额申购",
            suspended: "暂停申购",
          } as Record<string, string>
        )[f.purchase_status ?? ""] ??
        f.purchase_status ??
        (f.can_purchase === false ? "暂停" : "—")
      );
    case "avg_premium_3d":
      return pct(f.avg_premium_3d);
  }
}
export function Card({
  f,
  star,
  show,
  estimated,
  columns,
}: {
  f: Fund;
  star: ReactNode;
  show: () => void;
  estimated: boolean;
  columns: Column[];
}) {
  const [more, expand] = useState(false);
  const premium = estimated ? f.est_premium_rate : f.premium_rate;
  const rest = columns.filter(
    (k) => k !== "close" && k !== "nav" && k !== "change_pct",
  );
  return (
    <article className="fund">
      <div className="line">
        <button className="name" onClick={show}>
          {f.name}
          <small>
            {f.code}　{f.market} {cross(f) && "跨境"} {f.is_suspended && "停牌"}
          </small>
        </button>
        {star}
      </div>
      <div className="metrics">
        <div>
          <small>场内价</small>
          {metric(f, "close", estimated)}
        </div>
        <div>
          <small>{estimated ? "估算折溢价" : "折溢价率"}</small>
          <strong className={tone(premium)}>{pct(premium)}</strong>
          <small>涨跌 {pct(f.change_pct)}</small>
        </div>
        <div>
          <small>{estimated ? "估算净值" : "确认净值"}</small>
          {metric(f, "nav", estimated)}
        </div>
      </div>
      {more && (
        <dl>
          {rest.map((c) => (
            <div key={c}>
              <dt>
                {c === "other_nav"
                  ? estimated
                    ? "确认净值"
                    : "估算净值"
                  : c === "other_rate"
                    ? estimated
                      ? "确认折溢价"
                      : "估算折溢价"
                    : labels[c]}
              </dt>
              <dd>{metric(f, c, estimated)}</dd>
            </div>
          ))}
        </dl>
      )}
      {rest.length > 0 && (
        <button
          className="more"
          aria-expanded={more}
          onClick={() => expand(!more)}
        >
          {more ? "收起指标" : "更多指标"}
          {more ? <ChevronUp /> : <ChevronDown />}
        </button>
      )}
    </article>
  );
}
export function Dates({
  rows,
  live,
  last,
}: {
  rows: Fund[];
  live: boolean;
  last?: string | null;
}) {
  const dates = [
    ...new Set(rows.flatMap((r) => (r.trade_date ? [r.trade_date] : []))),
  ].sort();
  const estimates = [
    ...new Set(
      rows.flatMap((r) => (r.est_nav_time ? [time(r.est_nav_time)] : [])),
    ),
  ];
  const date = dates.at(-1);
  const stale =
    dates.some((d) =>
      last
        ? d < last
        : Date.now() - Date.parse(d + "T15:00:00+08:00") > 4 * 86400000,
    ) ||
    (!!date &&
      Date.now() - Date.parse(date + "T15:00:00+08:00") > 4 * 86400000);
  return (
    <div className="dates">
      <small>
        行情日期 {dates.length > 1 ? "多日，见各基金" : date || "—"} ·{" "}
        {live ? "行情快照" : "收盘数据"}
      </small>
      <small>
        估值时间 {estimates.length > 1 ? "见各基金" : estimates[0] || "暂无"}
      </small>
      {stale && <small className="stale">部分行情可能已过期</small>}
    </div>
  );
}
