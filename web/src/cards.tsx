import {
  cloneElement,
  isValidElement,
  useState,
  type ButtonHTMLAttributes,
  type ReactNode,
} from "react";
import {
  CalendarDays,
  CircleCheck,
  Clock3,
  TriangleAlert,
  ChevronDown,
  ChevronUp,
} from "lucide-react";
import {
  pct,
  tone,
  money,
  decimal,
  type Fund,
  cross,
  time,
  publicMarket,
  priceDay,
  quoteNote,
  purchaseState,
  marketState,
} from "./api";
import { labels, type Column } from "./columns";
function asOf(value?: string | null, estimated = false) {
  if (!value) return <small>{estimated ? "时点未知" : "—"}</small>;
  const label = estimated ? time(value) : value;
  return (
    <small>
      <time dateTime={value}>{label}</time>
    </small>
  );
}
export function metric(f: Fund, c: Column, estimated: boolean) {
  switch (c) {
    case "close":
      return (
        <>
          {decimal(f.price, 3)}
          {asOf(publicMarket ? priceDay(f) : f.trade_date)}
        </>
      );
    case "nav":
      return (
        <>
          {decimal(estimated ? f.est_nav : f.nav, 4)}
          {estimated ? asOf(f.est_nav_time, true) : asOf(f.nav_date)}
        </>
      );
    case "other_nav":
      return (
        <>
          {decimal(estimated ? f.nav : f.est_nav, 4)}
          {estimated ? asOf(f.nav_date) : asOf(f.est_nav_time, true)}
        </>
      );
    case "other_rate": {
      const n = estimated ? f.premium_rate : f.est_premium_rate;
      return <span className={tone(n)}>{pct(n)}</span>;
    }
    case "is_suspended":
      if (publicMarket) return marketState(f);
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
      return (publicMarket ? priceDay(f) : f.trade_date) || "—";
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
      if (publicMarket) return purchaseState(f);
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
      return (
        <span className={tone(f.avg_premium_3d)}>{pct(f.avg_premium_3d)}</span>
      );
  }
}
function QuoteDates({ f, estimated }: { f: Fund; estimated: boolean }) {
  const trade = f.trade_date;
  const nav = estimated ? f.est_nav_time : f.nav_date;
  const same = !estimated && trade && trade === nav;
  const sameYear =
    trade &&
    nav &&
    /^\d{4}-\d{2}-\d{2}$/.test(nav) &&
    nav.slice(0, 4) === trade.slice(0, 4);
  return (
    <small className="quoteDates">
      <span>
        {same ? "行情及净值" : "行情"}{" "}
        {trade ? <time dateTime={trade}>{trade}</time> : "—"}
      </span>
      {!same && (
        <span>
          {estimated ? "估值" : "净值"}{" "}
          {nav ? (
            <time
              dateTime={nav}
              title={nav}
              aria-label={estimated ? time(nav) : nav}
            >
              {estimated ? time(nav) : sameYear ? nav.slice(5) : nav}
            </time>
          ) : estimated ? (
            "时点未知"
          ) : (
            "—"
          )}
        </span>
      )}
    </small>
  );
}
function ClassicCard({
  f,
  star,
  show,
}: {
  f: Fund;
  star: ReactNode;
  show: () => void;
}) {
  const rate = pct(f.premium_rate);
  const sign = tone(f.premium_rate);
  const shade =
    sign === "up" ? "mc-pos" : sign === "down" ? "mc-neg" : "mc-zero";
  // Reuse the parent toggle's accessible label, disabled state and handler.
  const toggle = isValidElement<ButtonHTMLAttributes<HTMLButtonElement>>(star)
    ? star
    : null;
  const active = toggle?.props["aria-pressed"] === true;
  return (
    <article
      className="mobile-card"
      data-code={f.code}
      aria-label={f.name}
      onClick={(event) => {
        if (event.target instanceof Element && !event.target.closest("button"))
          show();
      }}
    >
      <div className="mc-top-row">
        <span className="mc-code">{f.code}</span>
        <button type="button" className="mc-name" title={f.name} onClick={show}>
          {f.name}
        </button>
        {f.is_suspended && <span className="mc-status-badge">停牌</span>}
        {toggle
          ? cloneElement(
              toggle,
              {
                className: active ? "mc-fav-btn mc-fav--active" : "mc-fav-btn",
              },
              active ? "★" : "☆",
            )
          : star}
      </div>
      <div className="mc-right">
        <span className={"mc-premium " + shade}>
          <span className="prem-main">{rate === "—" ? "--" : rate}</span>
        </span>
        <span className="quote-date">价格日 {priceDay(f) ?? "未知"}</span>
      </div>
      {(quoteNote(f) ||
        f.can_purchase === false ||
        f.purchase_status === "suspended") && (
        <small className="quote-note">
          {[
            quoteNote(f),
            (f.can_purchase === false || f.purchase_status === "suspended") &&
              purchaseState(f),
          ]
            .filter(Boolean)
            .join(" · ")}
        </small>
      )}
      <div className="mc-profit-row">
        <span className="mc-profit-label">确认净值</span>
        <span className="mc-profit-val">{decimal(f.nav, 4)}</span>
        {f.nav_date && (
          <time className="mc-profit-label" dateTime={f.nav_date}>
            {f.nav_date}
          </time>
        )}
        <button
          type="button"
          className="mc-profit-help"
          title="查看基金详情"
          aria-label={"查看基金详情 " + f.code}
          onClick={show}
        >
          ?
        </button>
      </div>
    </article>
  );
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
  if (publicMarket) return <ClassicCard f={f} star={star} show={show} />;
  const premium = estimated ? f.est_premium_rate : f.premium_rate;
  const rest = columns.filter(
    (k) => k !== "close" && k !== "nav" && k !== "change_pct",
  );
  return (
    <article className="fund" aria-labelledby={"fund-" + f.code}>
      <div className="line">
        <button className="name" id={"fund-" + f.code} onClick={show}>
          {f.name}
          <small>
            <span>{f.code}</span> {f.market}{" "}
            {cross(f) && <span className="crossMarket">跨境</span>}{" "}
            {f.is_suspended && <span className="halted">停牌</span>}{" "}
            <span className="movement">
              涨跌{" "}
              <span className={tone(f.change_pct)}>{pct(f.change_pct)}</span>
            </span>
          </small>
        </button>
        {star}
      </div>
      <div className="metrics">
        <div>
          <small>场内价</small>
          {decimal(f.price, 3)}
        </div>
        <div>
          <small>{estimated ? "估算折溢价" : "折溢价率"}</small>
          <strong className={tone(premium)}>{pct(premium)}</strong>
        </div>
        <div>
          <small>{estimated ? "估算净值" : "确认净值"}</small>
          {decimal(estimated ? f.est_nav : f.nav, 4)}
        </div>
      </div>
      {more && (
        <dl id={"more-" + f.code}>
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
      <div className="quoteFoot">
        <QuoteDates f={f} estimated={estimated} />
        {rest.length > 0 && (
          <button
            className="more"
            aria-expanded={more}
            aria-controls={more ? "more-" + f.code : undefined}
            onClick={() => expand(!more)}
          >
            {more ? "收起指标" : "更多指标"}
            {more ? <ChevronUp /> : <ChevronDown />}
          </button>
        )}
      </div>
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
  const estimates = Array.from(
    new Set(rows.flatMap((r) => (r.est_nav_time ? [r.est_nav_time] : []))),
  );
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
    <div className="dates" data-live={live && date ? "true" : undefined}>
      <small className="quoteState">{live ? "行情快照" : "收盘数据"}</small>
      <small>
        <CalendarDays aria-hidden="true" />
        行情日期 {dates.length > 1 ? "多日，见各基金" : date || "—"}
      </small>
      {publicMarket ? (
        <small>
          <CircleCheck aria-hidden="true" />
          采用确认净值
        </small>
      ) : (
        <small>
          <Clock3 aria-hidden="true" />
          估值时间{" "}
          {estimates.length > 1
            ? "见各基金"
            : estimates[0]
              ? time(estimates[0])
              : "暂无"}
        </small>
      )}
      {stale && (
        <small className="stale">
          <TriangleAlert aria-hidden="true" />
          部分行情可能已过期
        </small>
      )}
    </div>
  );
}
