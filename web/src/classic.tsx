import { useEffect, useRef, useState, type ReactNode } from "react";
import { Modal, terms } from "./account";
import {
  type Board,
  type Fund,
  type MarketHealth,
  pct,
  tone,
  time,
  quoteNote,
  marketState,
  purchaseState,
} from "./api";
import { Card, metric } from "./cards";
import { type Column, labels } from "./columns";

export function ClassicWelcome({ accept }: { accept: () => void }) {
  const dialog = useRef<HTMLDialogElement>(null);
  useEffect(() => {
    const el = dialog.current!;
    el.showModal();
    el.focus({ preventScroll: true });
    return () => el.close();
  }, []);
  return (
    <dialog
      className="welcome-overlay"
      id="welcomeOverlay"
      ref={dialog}
      onCancel={(e) => e.preventDefault()}
      aria-labelledby="welcome-title"
    >
      <div className="welcome-modal">
        <div className="welcome-header">
          <h2 id="welcome-title">欢迎使用 金快查</h2>
          <p className="welcome-sub">全市场 LOF 与 ETF 基金折溢价监控系统</p>
        </div>
        <div className="welcome-body">
          <div className="welcome-section">
            <h3>使用须知</h3>
            <p>使用本工具前，请仔细阅读并确认您同意本站的{terms}。</p>
          </div>
          <div className="welcome-section">
            <h3>开发者的话</h3>
            <p>
              金快查由个人开发者独立开发维护。行情可能有延迟，折溢价按确认净值计算。本站信息仅供参考，不构成投资建议。新版自选仅保存在当前浏览器，原账号与云端收藏请从用户中心进入旧版查看。
            </p>
          </div>
          <div className="welcome-section">
            <h3>交流反馈</h3>
            <p>
              我们非常重视您的使用体验！如果您发现数据有误、功能异常，或有改进建议，欢迎反馈。
            </p>
            <p className="welcome-hint">
              反馈时请注明所在页面和遇到的问题，请勿提交账号、持仓或其他个人信息。
            </p>
            <a
              className="welcome-qq"
              href="/pages/privacy.html"
              target="_blank"
              rel="noreferrer"
            >
              查看反馈与联系渠道
            </a>
          </div>
        </div>
        <div className="welcome-footer">
          <button
            className="welcome-agree"
            id="welcomeAgreeBtn"
            onClick={accept}
          >
            同意并进入
          </button>
          <p className="welcome-remind">
            点击即表示您已阅读并同意用户协议与隐私政策
          </p>
        </div>
      </div>
    </dialog>
  );
}

type HeaderProps = {
  home: boolean;
  dark: boolean;
  theme: (value: boolean) => void;
  account: () => void;
  refresh: () => void;
  busy: boolean;
};
function Header({ home, dark, theme, account, refresh, busy }: HeaderProps) {
  return (
    <header className="header">
      <div className="header-brand">
        <img src="/brand.png" className="brand-icon" alt="" />
        <h1>金快查</h1>
      </div>
      <div className="header-info">
        {home && (
          <>
            <span className="market-status">确认净值</span>
            <span className="landing-timestamp">--</span>
          </>
        )}
        <button
          className="btn-dark-mode"
          aria-label={dark ? "切换浅色模式" : "切换深色模式"}
          onClick={() => theme(!dark)}
        >
          {dark ? "☀️" : "🌙"}
        </button>
        {home ? (
          <button className="user-center-link" onClick={account}>
            用户中心
          </button>
        ) : (
          <button
            className="btn-manual-refresh"
            aria-label="刷新数据"
            disabled={busy}
            onClick={refresh}
          >
            <svg
              className="refresh-icon"
              width="32"
              height="32"
              viewBox="0 0 32 32"
              aria-hidden="true"
            >
              <defs>
                <linearGradient id="coin" x2="0" y2="1">
                  <stop stopColor="#ffd700" />
                  <stop offset="1" stopColor="#ff8c00" />
                </linearGradient>
              </defs>
              <ellipse cx="16" cy="20" rx="12" ry="8" fill="url(#coin)" />
              <ellipse cx="16" cy="18" rx="10" ry="6" fill="#ffe04b" />
              <ellipse cx="16" cy="14" rx="6" ry="4" fill="url(#coin)" />
              <ellipse cx="16" cy="13" rx="4" ry="2.5" fill="#fff2bf" />
            </svg>
          </button>
        )}
      </div>
    </header>
  );
}
const entries = [
  ["lof", "LOF基金", "全市场 LOF 折溢价与历史走势"],
  ["etf", "ETF基金", "查看 ETF 场内价格与确认净值"],
  ["favorites", "基金收藏", "关注基金追踪，自选列表管理"],
] as const;
function Landing(props: HeaderProps) {
  return (
    <div id="view-landing">
      <div className="landing-container">
        <Header {...props} />
        <section className="hero">
          <h2 className="hero-tagline">
            <span className="hl-line">
              <span className="hl-text">让理财不再</span>
              <span className="hl-dim">小众</span>
            </span>
            <span className="hl-line hl-line--gap">
              <span className="hl-text">让金融普惠</span>
              <span className="hl-focus">大众</span>
            </span>
          </h2>
        </section>
        <nav aria-label="基金板块" className="entry-list">
          {entries.map(([path, title, desc]) => (
            <a
              className="entry-item entry-active"
              href={"#/" + path}
              key={path}
            >
              <div className="entry-left">
                <span className="entry-title">{title}</span>
                <span className="entry-desc">{desc}</span>
              </div>
            </a>
          ))}
        </nav>
        <footer className="footer">
          <p>数据来源：东方财富、天天基金、上交所、深交所</p>
          <p className="risk-warning">
            本站所有信息和数据仅供参考。
            <br />
            所有信息均不构成投资建议，请注意投资风险。
          </p>
          <p className="legal-links">
            <a href="/pages/agreement.html" rel="noreferrer">
              用户协议
            </a>
            <span className="divider">|</span>
            <a href="/pages/privacy.html" rel="noreferrer">
              隐私政策
            </a>
          </p>
          <p className="footer-credit">@金快查 2026 | @MistyBridge</p>
        </footer>
      </div>
    </div>
  );
}
type Query = { sort: string; order: string; size: number; page: number };
type Props = HeaderProps & {
  board: Board;
  rows: Fund[];
  total: number;
  pages: number;
  dataTime?: string | null;
  health?: MarketHealth;
  includeReference: boolean;
  toggleReference: () => void;
  warning: string;
  notice: string;
  dismiss: () => void;
  mobile: boolean;
  columns: Column[];
  star: (f: Fund) => ReactNode;
  show: (f: Fund) => void;
  search: string;
  type: (s: string) => void;
  compose: (v: boolean) => void;
  q: Query;
  update: (p: Partial<Query>) => void;
  sort: (key: string) => void;
  filter: ReactNode;
  filtered: boolean;
  settings: () => void;
  edit: () => void;
  clear: () => void;
};
type Key = Column | "premium_rate" | "name" | "code";
const captions: Partial<Record<Key, string>> = {
  code: "代码",
  name: "名称",
  premium_rate: "折溢价",
  nav: "净值",
  avg_premium_3d: "三日均溢",
  close: "场内价",
  amount: "成交额",
};
function label(k: Key) {
  return captions[k] ?? labels[k as Column];
}
function Table({ q, columns, sort, star, show, rows, busy }: Props) {
  const keys: Key[] = ["code", "name", ...columns];
  const pos = keys.indexOf("nav");
  keys.splice(pos < 0 ? 2 : pos + 1, 0, "premium_rate");
  return (
    <div
      className="table-viewport"
      id="tableViewport"
      role="region"
      aria-label="基金行情"
      aria-busy={busy}
      tabIndex={0}
    >
      <table className="fund-table" id="fundTable">
        <thead>
          <tr id="tableHeaderRow">
            {keys.map((key) => {
              if (key === "is_suspended")
                return (
                  <th scope="col" data-key={key} key={key}>
                    {label(key)}
                  </th>
                );
              const field = key === "data_date" ? "trade_date" : key;
              const selected = q.sort === field;
              return (
                <th
                  scope="col"
                  key={key}
                  data-key={key}
                  className={selected ? "sorted" : ""}
                  aria-sort={
                    selected
                      ? q.order === "asc"
                        ? "ascending"
                        : "descending"
                      : undefined
                  }
                >
                  <button onClick={() => sort(field)}>
                    {label(key)}
                    <span aria-hidden="true" className="sort-icon">
                      {selected ? (q.order === "asc" ? "↑" : "↓") : "↕"}
                    </span>
                  </button>
                </th>
              );
            })}
          </tr>
        </thead>
        <tbody id="fundTableBody">
          {rows.map((f) => (
            <tr key={f.code}>
              <td className="fund-code" data-key="code">
                {star(f)}
                <span>{f.code}</span>
              </td>
              <td className="fund-name" data-key="name">
                <button className="name" title={f.name} onClick={() => show(f)}>
                  {f.name}
                </button>
                {(f.is_suspended ||
                  f.can_purchase === false ||
                  f.purchase_status === "suspended") && (
                  <small>
                    {[
                      f.is_suspended && marketState(f),
                      (f.can_purchase === false ||
                        f.purchase_status === "suspended") &&
                        purchaseState(f),
                    ]
                      .filter(Boolean)
                      .join(" · ")}
                  </small>
                )}
              </td>
              {keys.slice(2).map((k) =>
                k === "premium_rate" ? (
                  <td key={k} className="premium-rate" data-key={k}>
                    <strong className={tone(f.premium_rate)}>
                      {pct(f.premium_rate)}
                    </strong>
                    {quoteNote(f) && (
                      <small className="quote-note">{quoteNote(f)}</small>
                    )}
                  </td>
                ) : (
                  <td key={k} data-key={k}>
                    {metric(f, k as Column, false)}
                  </td>
                ),
              )}
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}

export function Classic(p: Props) {
  const [help, setHelp] = useState<string>();
  const { board, mobile, rows, total, q, pages, update, busy } = p;
  const fav = board === "favorites";
  const start = (q.page - 1) * q.size;

  if (p.home) return <Landing {...p} />;
  return (
    <div id="view-data">
      <div className="container">
        <Header {...p} />
        <nav className="spa-nav" id="spaNav">
          <a href="#/" className="spa-nav-back">
            ← 返回首页
          </a>
          <div className="spa-nav-tabs">
            <a
              href="#/lof"
              data-mode="lof"
              className={"spa-nav-tab" + (!fav ? " active" : "")}
              aria-current={fav ? undefined : "page"}
            >
              基金数据
            </a>
            <a
              href="#/favorites"
              data-mode="favorites"
              className={"spa-nav-tab" + (fav ? " active" : "")}
              aria-current={fav ? "page" : undefined}
            >
              基金收藏
            </a>
          </div>
        </nav>
        <div className="main-content">
          <main className="content">
            <div className="toolbar">
              <div className="search-box">
                <select
                  className="fund-type-select"
                  id="fundTypeSelect"
                  aria-label="基金板块"
                  value={board}
                  onChange={(e) => (location.hash = "/" + e.target.value)}
                >
                  {entries.map(([path, title]) => (
                    <option key={path} value={path}>
                      {title}
                    </option>
                  ))}
                </select>
                <div className="search-input-wrap">
                  <input
                    id="searchInput"
                    type="search"
                    aria-label="搜索基金"
                    placeholder="代码/名称"
                    value={p.search}
                    maxLength={64}
                    onCompositionStart={() => p.compose(true)}
                    onCompositionEnd={() => p.compose(false)}
                    onChange={(e) => p.type(e.target.value)}
                    autoComplete="off"
                  />
                </div>
                <button
                  id="settingsBtn"
                  className="btn-settings"
                  onClick={p.settings}
                >
                  设置{p.filtered ? " •" : ""}
                </button>
                <button
                  id="colConfigBtn"
                  className="btn-settings btn-col-config"
                  onClick={p.edit}
                >
                  编辑
                </button>
              </div>
              <span className="market-status" id="marketStatus">
                确认净值
              </span>
              <span className="toolbar-timestamp" id="toolbarTimestamp">
                {p.dataTime ? "响应 " + time(p.dataTime) + " · " : ""}5分钟刷新
              </span>
              <div className="mobile-sort-btns">
                {["溢价", "折价"].map((v, i) => {
                  const order = i ? "asc" : "desc",
                    active = q.sort === "premium_rate" && q.order === order;
                  return (
                    <div className="sort-btn-row" key={v}>
                      <button
                        className={"btn-sort-mode" + (active ? " active" : "")}
                        aria-pressed={active}
                        onClick={() => update({ sort: "premium_rate", order })}
                      >
                        {v}模式
                      </button>
                      <button
                        className="btn-arb-help"
                        aria-label={v + "说明"}
                        onClick={() => setHelp(v)}
                      >
                        ?
                      </button>
                    </div>
                  );
                })}
              </div>
              <div className="pagination-info" role="status">
                {busy ? (
                  "正在加载…"
                ) : (
                  <>
                    显示{" "}
                    <span id="shownRecords">
                      {rows.length ? start + 1 : 0}-{start + rows.length}
                    </span>{" "}
                    条，共 <span id="totalRecords">{total}</span> 条
                  </>
                )}
              </div>
            </div>
            {p.health && (
              <div className="quote-summary">
                <span>
                  {p.health.baseline
                    ? "基准日 " + p.health.baseline
                    : "基准日未知或不一致"}
                  {p.health.sourceTime &&
                    " · 批次最新报价 " + time(p.health.sourceTime)}
                </span>
                {!fav && (
                  <button
                    id="showReference"
                    aria-pressed={p.includeReference}
                    onClick={p.toggleReference}
                  >
                    {p.includeReference ? "仅看当期" : "查看旧价与待核"}（
                    {p.health.reference}）
                  </button>
                )}
                <details>
                  <summary>
                    {fav ? "已匹配" : "收到"} {p.health.received} 只 · 状态说明
                  </summary>
                  <p>
                    本次查询于北京时间{" "}
                    {time(new Date(p.health.checked).toISOString())}{" "}
                    完成。响应时间不是报价时间。
                  </p>
                  <p>
                    筛选前共 {p.health.received} 只，场内状态未知{" "}
                    {p.health.unknown} 只，旧价或待核 {p.health.reference} 只。
                    {fav
                      ? "收藏保留非当期和暂停项。"
                      : "按当前展示规则排除 " +
                        p.health.excluded +
                        " 只，另应用搜索与数值筛选。"}
                  </p>
                  <p>
                    非当期记录列在末尾，不计入当期统计。折溢价按对应价格日的确认净值计算，披露可能滞后。行情不代表可交易、申购或赎回，请查看详情。
                  </p>
                </details>
              </div>
            )}
            {p.health &&
              (p.health.unavailable.length > 0 || p.health.missing > 0) && (
                <p role="alert" className="quote-notice">
                  {p.health.unavailable.length > 0 &&
                    p.health.unavailable.join("、") + " 行情暂不可用。"}
                  {p.health.missing > 0 &&
                    p.health.missing + " 只自选暂未匹配。"}
                  本机自选仍保留。
                  <button disabled={busy} onClick={p.refresh}>
                    重试
                  </button>
                </p>
              )}
            {p.filter}
            {p.notice && (
              <p role="alert">
                {p.notice}
                <button onClick={p.dismiss}>知道了</button>
              </p>
            )}
            {p.warning && (
              <p role="alert" className="quote-notice">
                {p.warning}
                {rows.length > 0 && "，保留上次数据，可能已过期"}
                <button disabled={busy} onClick={p.refresh}>
                  重试
                </button>
              </p>
            )}
            {mobile ? (
              <div
                className="mobile-card-list"
                id="mobileCardList"
                aria-busy={busy}
              >
                {rows.map((f) => (
                  <Card
                    key={f.code}
                    f={f}
                    estimated={false}
                    columns={p.columns}
                    star={p.star(f)}
                    show={() => p.show(f)}
                  />
                ))}
              </div>
            ) : (
              <Table {...p} />
            )}
            {!busy && !rows.length && !p.warning && !p.health?.missing && (
              <div className="empty-state" role="status">
                {p.search || p.filtered ? (
                  <>
                    没有符合条件的基金
                    <button onClick={p.clear}>清除筛选</button>
                  </>
                ) : fav ? (
                  "点亮基金旁的星标，添加自选"
                ) : p.health?.received ? (
                  "当前展示条件下暂无基金，请查看旧价与待核或调整设置"
                ) : (
                  "暂无可展示的基金"
                )}
              </div>
            )}
            <div className="pagination-bar" id="paginationBar">
              <button
                id="firstPageBtn"
                className="page-btn"
                disabled={busy || q.page <= 1}
                onClick={() => update({ page: 1 })}
              >
                首页
              </button>
              <button
                id="prevPageBtn"
                className="page-btn"
                disabled={busy || q.page <= 1}
                onClick={() => update({ page: q.page - 1 })}
              >
                上一页
              </button>
              <span className="page-info" id="pageInfo">
                第 {q.page} 页 / 共 {pages} 页
              </span>
              <button
                id="nextPageBtn"
                className="page-btn"
                disabled={busy || q.page >= pages}
                onClick={() => update({ page: q.page + 1 })}
              >
                下一页
              </button>
              <button
                id="lastPageBtn"
                className="page-btn"
                disabled={busy || q.page >= pages}
                onClick={() => update({ page: pages })}
              >
                末页
              </button>
              <select
                aria-label="每页显示"
                className="page-size-select"
                id="pageSizeSelect"
                value={q.size}
                onChange={(e) => update({ size: Number(e.target.value) })}
              >
                {[20, 50, 100, 200].map((n) => (
                  <option key={n} value={n}>
                    {n}条/页
                  </option>
                ))}
              </select>
            </div>
          </main>
        </div>
        {help && (
          <Modal title={help + "说明"} close={() => setHelp(undefined)}>
            <p>
              场内价{help === "溢价" ? "高于" : "低于"}确认净值时为{help}
              。折溢价率按场内价除以确认净值再减一计算。行情与净值的日期可能不同，不代表可获得的收益。
            </p>
          </Modal>
        )}
      </div>
    </div>
  );
}
