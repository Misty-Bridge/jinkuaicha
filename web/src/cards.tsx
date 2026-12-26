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
    case "change_pct":
      return <span className={tone(f.change_pct)}>{pct(f.change_pct)}</span>;
    case "turnover_rate":
      return f.turnover_rate == null ? "—" : decimal(f.turnover_rate) + "%";
    case "amount":
      return money(f.amount);
    case "volume":
      return decimal(f.volume, 0);
    case "purchase_status":
      return f.purchase_status ?? (f.can_purchase === false ? "暂停" : "—");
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
  const rest = [
    ...columns,
    ...(Object.keys(labels) as Column[]).filter((k) => !columns.includes(k)),
  ].filter((k) => k !== "close" && k !== "nav");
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
              <dt>{labels[c]}</dt>
              <dd>{metric(f, c, estimated)}</dd>
            </div>
          ))}
        </dl>
      )}
      <button
        className="more"
        aria-expanded={more}
        onClick={() => expand(!more)}
      >
        {more ? "收起指标" : "更多指标"}
        {more ? <ChevronUp /> : <ChevronDown />}
      </button>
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
