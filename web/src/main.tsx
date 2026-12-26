import workerURL from "./sw.ts?worker&url";
import { Columns, standard, labels, readColumns } from "./columns";
import { Card, metric, Dates } from "./cards";
import { useEffect, useState } from "react";
import { createRoot } from "react-dom/client";
import {
  ArrowDown,
  ArrowUp,
  ArrowUpDown,
  ChevronLeft,
  ChevronRight,
  ChartNoAxesCombined,
  Moon,
  RefreshCw,
  Search,
  SlidersHorizontal,
  Star,
  Sun,
  UserRound,
} from "lucide-react";
import {
  list,
  request,
  type Board,
  type Fund,
  message,
  pct,
  tone,
  cross,
} from "./api";
import {
  Login,
  Modal,
  Profile,
  settings,
  terms,
  useAccount,
  type Settings,
} from "./account";
import { Detail } from "./detail";
import "./style.css";
let agreed = false;
try {
  localStorage.removeItem("sb_remember_pwd");
} catch {}
try {
  agreed = sessionStorage.getItem("jkc_next_agreed") === "yes";
} catch {}
const boards = { lof: "LOF 基金", etf: "ETF 基金", favorites: "我的自选" };
function current(): Board {
  return location.hash === "#/etf"
    ? "etf"
    : location.hash === "#/favorites"
      ? "favorites"
      : "lof";
}
const defaults = {
  page: 1,
  size: 50,
  sort: "premium_rate",
  order: "desc",
  search: "",
  premium_min: "",
  premium_max: "",
  amount_min: "",
  amount_max: "",
  turnover_min: "",
  fund_type: "",
  show_suspended: true,
};
function App() {
  const a = useAccount();
  const [cards, layout] = useState(
    () => matchMedia("(max-width:680px)").matches,
  );
  const [columns, configure] = useState(standard),
    [editing, edit] = useState(false);
  const [ready, accept] = useState(agreed),
    [board, choose] = useState(current),
    [dark, theme] = useState(false),
    [login, open] = useState(/^#\/(verify|reset)$/.test(location.hash));
  const [detail, show] = useState<Fund>(),
    [filters, expand] = useState(false),
    [estimated, estimate] = useState(false);
  const [q, set] = useState(defaults),
    [search, type] = useState("");
  const [snapshot, save] = useState<Awaited<ReturnType<typeof list>>>(),
    [busy, wait] = useState(true),
    [error, fail] = useState(""),
    [offline, disconnect] = useState(!navigator.onLine);
  const [tick, bump] = useState(0);
  function refresh() {
    bump((t) => t + 1);
  }
  function update(p: Partial<typeof q>) {
    set((prev) => ({ ...prev, page: 1, ...p }));
  }
  function apply(p: Settings) {
    configure(readColumns(p.columns_config));
    theme(
      p.dark_mode === "auto"
        ? matchMedia("(prefers-color-scheme:dark)").matches
        : p.dark_mode === "dark",
    );
    update({ size: p.page_size, show_suspended: p.show_suspended });
  }
  useEffect(() => {
    document.documentElement.classList.toggle("dark", dark);
  }, [dark]);
  useEffect(() => {
    if (!a.auth) {
      update({ size: 50, show_suspended: true });
      theme(false);
      configure(standard);
      edit(false);
      return;
    }
    const c = new AbortController();
    request("settings", { auth: a.auth, signal: c.signal })
      .then((r) => {
        if (!c.signal.aborted) {
          const prefs = settings.parse(r.data);
          apply(prefs);
          if (
            (!location.hash || location.hash === "#/") &&
            ["etf", "favorites"].includes(prefs.default_page)
          )
            location.hash = "/" + prefs.default_page;
        }
      })
      .catch((e) => {
        if (!c.signal.aborted && a.auth) a.fail(e, a.auth);
      });
    return () => c.abort();
  }, [a.auth]);
  useEffect(() => {
    function navigate() {
      if (/^#\/(verify|reset)$/.test(location.hash)) {
        open(true);
        return;
      }
      choose(current());
      type("");
      set((prev) => ({
        ...defaults,
        size: prev.size,
        show_suspended: prev.show_suspended,
      }));
      expand(false);
      estimate(false);
      show(undefined);
      open(false);
    }
    function connectivity() {
      disconnect(!navigator.onLine);
      if (navigator.onLine) refresh();
    }
    window.addEventListener("hashchange", navigate);
    window.addEventListener("online", connectivity);
    window.addEventListener("offline", connectivity);
    const t = setInterval(() => {
      if (!document.hidden && navigator.onLine) refresh();
    }, 300000);
    return () => {
      clearInterval(t);
      window.removeEventListener("hashchange", navigate);
      window.removeEventListener("online", connectivity);
      window.removeEventListener("offline", connectivity);
    };
  }, []);
  useEffect(() => {
    const normalized = search.trim();
    if (normalized === q.search) return;
    const id = setTimeout(() => update({ search: normalized }), 300);
    return () => clearTimeout(id);
  }, [search, q.search]);
  const [group, selectGroup] = useState(0);
  const count = Math.ceil((a.codes?.length ?? 0) / 100),
    index = Math.min(group, Math.max(count - 1, 0));
  const fav = board === "favorites";
  const params = new URLSearchParams({
    page: String(q.page),
    size: String(q.size),
    sort: q.sort,
    order: q.order,
  });
  if (!fav) params.set("filter_mode", board);
  else if (a.codes?.length)
    params.set(
      "codes",
      a.codes.slice(index * 100, index * 100 + 100).join(","),
    );
  for (const k of [
    "search",
    "fund_type",
    "premium_min",
    "premium_max",
    "amount_min",
    "amount_max",
    "turnover_min",
  ] as const)
    if (q[k]) params.set(k, q[k]);

  if (!q.show_suspended) params.set("show_suspended", "false");
  const query = params.toString();
  const enabled = ready && (!fav || !!a.codes?.length);
  const snap = enabled && snapshot?.query === query ? snapshot : undefined;
  const k = snap?.meta.kpi;
  const pages = Math.max(1, Math.ceil((snap?.meta.total ?? 0) / q.size));
  useEffect(() => {
    if (!enabled) {
      wait(false);
      fail("");
      save(undefined);
      return;
    }
    const c = new AbortController();
    wait(true);
    fail("");
    list(query, c.signal)
      .then((r) => {
        if (c.signal.aborted) return;
        if (q.page > 1 && !r.rows.length) {
          update({ page: 1 });
          return;
        }
        save(r);
      })
      .catch((e) => {
        if (!c.signal.aborted) fail(message(e));
      })
      .finally(() => {
        if (!c.signal.aborted) wait(false);
      });
    return () => c.abort();
  }, [enabled, query, tick, q.page]);
  function star(f: Fund) {
    const on = !!a.codes?.includes(f.code);
    return (
      <button
        className="star"
        aria-label={(on ? "取消自选 " : "加入自选 ") + f.name}
        aria-pressed={on}
        disabled={!a.codes || a.busy}
        onClick={() => void a.toggle(f.code)}
      >
        <Star fill={on ? "currentColor" : "none"} />
      </button>
    );
  }
  const premium = estimated ? "est_premium_rate" : "premium_rate",
    nav = estimated ? "est_nav" : "nav";
  function sort(key: string) {
    update({
      sort: key,
      order: q.sort === key && q.order === "desc" ? "asc" : "desc",
    });
  }
  const cols = [
    ["name", "基金名称"],
    [premium, estimated ? "估算折溢价" : "折溢价率"],
    ...columns.map((c) => [
      c === "nav" ? nav : c,
      c === "nav"
        ? estimated
          ? "估算净值"
          : "确认净值"
        : c === "close"
          ? snap?.meta.data_type === "realtime"
            ? "现价"
            : "收盘价"
          : labels[c],
    ]),
  ] as [string, string][];
  const sortable = (key: string) =>
    key !== "avg_premium_3d" && key !== "purchase_status";
  function clear() {
    expand(false);
    type("");
    set({ ...defaults, size: q.size });
    estimate(false);
  }
  const filtersOn = !!(
    q.fund_type ||
    q.premium_min ||
    q.premium_max ||
    q.amount_min ||
    q.amount_max ||
    q.turnover_min ||
    !q.show_suspended
  );
  const warning = offline ? "当前离线，联网后自动重试" : error;
  function close() {
    open(false);
    if (/^#\/(verify|reset)$/.test(location.hash))
      history.replaceState(null, "", "#/" + board);
  }
  return (
    <>
      <header>
        <div className="wrap">
          <a className="brand" href="#/">
            <img src="/brand.png" alt="" />
            金快查
          </a>
          <nav>
            {(Object.keys(boards) as Board[]).map((b) => (
              <a
                key={b}
                href={"#/" + b}
                aria-current={board === b ? "page" : undefined}
              >
                {boards[b]}
              </a>
            ))}
          </nav>
          <button
            onClick={() => theme(!dark)}
            aria-label={dark ? "切换浅色模式" : "切换深色模式"}
          >
            {dark ? <Sun /> : <Moon />}
          </button>
          <button className="user" onClick={() => open(true)}>
            <UserRound />
            {a.auth ? "我的账户" : "用户中心"}
          </button>
        </div>
      </header>
      <main className="wrap">
        <div className="line intro">
          <div>
            <h1>
              {fav
                ? a.auth
                  ? "云端自选"
                  : "本机自选"
                : board.toUpperCase() + " 折溢价监控"}
            </h1>
            <Dates
              rows={snap?.rows ?? []}
              live={snap?.meta.data_type === "realtime"}
              last={snap?.meta.latest_trading_date}
            />
          </div>
          <div className="line">
            {" "}
            <button className="outline" disabled={busy} onClick={refresh}>
              <RefreshCw className={busy ? "spin" : ""} />
              刷新
            </button>
          </div>
        </div>
        {a.notice && (
          <p role="alert">
            {a.notice}
            <button onClick={() => a.say("")}>知道了</button>
          </p>
        )}
        {!a.codes && (
          <p role="status">
            {a.auth
              ? a.busy
                ? "正在同步云端自选"
                : "云端自选不可用"
              : "无法读取本机自选，已停止写入"}
            {a.auth && !a.busy && (
              <button onClick={() => a.auth && void a.load(a.auth)}>
                重新同步
              </button>
            )}
          </p>
        )}
        {fav && count > 1 && (
          <label>
            自选分组（筛选和排序仅限当前组）{" "}
            <select
              value={index}
              onChange={(e) => {
                selectGroup(+e.target.value);
                update({ page: 1 });
              }}
            >
              {Array.from({ length: count }, (_, i) => (
                <option key={i} value={i}>
                  第 {i + 1} 组
                </option>
              ))}
            </select>
          </label>
        )}
        <section aria-label="行情查询">
          <div className="tools">
            <label className="search">
              <Search />
              <input
                type="search"
                aria-label="搜索基金"
                placeholder="搜索基金名称或代码"
                maxLength={64}
                value={search}
                onChange={(e) => type(e.target.value)}
              />
            </label>
            <div className="switch">
              {["溢价", "折价"].map((v, i) => (
                <button
                  key={v}
                  aria-pressed={
                    q.sort === premium && q.order === (i ? "asc" : "desc")
                  }
                  onClick={() =>
                    update({ sort: premium, order: i ? "asc" : "desc" })
                  }
                >
                  {v}优先
                </button>
              ))}
            </div>
            <select
              aria-label="净值口径"
              value={estimated ? "est" : "nav"}
              onChange={(e) => {
                const est = e.target.value === "est";
                estimate(est);
                update({ sort: est ? "est_premium_rate" : "premium_rate" });
              }}
            >
              <option value="nav">确认净值</option>
              <option value="est">估算净值</option>
            </select>
            <button
              aria-expanded={filters}
              className="outline"
              onClick={() => expand(!filters)}
            >
              <SlidersHorizontal />
              筛选{filtersOn ? " •" : ""}
            </button>
          </div>
          {estimated && (
            <p className="summary">
              显示估算净值与估算折溢价，缺失时以横线标记。筛选阈值与统计仍按确认净值计算。
            </p>
          )}
          {filters && (
            <form
              className="filters"
              key={board + String(filtersOn) + String(q.show_suspended)}
              onSubmit={(e) => {
                e.preventDefault();
                const values = Object.fromEntries(
                  new FormData(e.currentTarget),
                );
                update({ ...values, show_suspended: !!values.show_suspended });
              }}
            >
              <label>
                基金类型
                <select name="fund_type" defaultValue={q.fund_type}>
                  <option value="">全部</option>
                  {[
                    "QDII",
                    "指数型-海外股票",
                    "指数型-股票",
                    "指数型-固收",
                    "指数型-其他",
                  ].map((t) => (
                    <option key={t}>{t}</option>
                  ))}
                </select>
              </label>
              {(
                [
                  ["premium_min", "确认折溢价下限 (%)"],
                  ["premium_max", "确认折溢价上限 (%)"],
                  ["amount_min", "最低成交额 (元)"],
                  ["amount_max", "最高成交额 (元)"],
                  ["turnover_min", "最低换手率 (%)"],
                ] as const
              ).map(([k, v]) => (
                <label key={k}>
                  {v}
                  <input
                    type="number"
                    name={k}
                    defaultValue={q[k]}
                    step="any"
                    min={k === "amount_min" ? 0 : undefined}
                  />
                </label>
              ))}
              <label>
                <input
                  type="checkbox"
                  name="show_suspended"
                  defaultChecked={q.show_suspended}
                />{" "}
                显示停牌
              </label>
              <button className="primary">应用</button>
              <button
                type="button"
                onClick={() => {
                  clear();
                  expand(false);
                }}
              >
                重置
              </button>
            </form>
          )}
          {warning && (
            <p role="alert">
              {warning}
              {snap ? "，保留上次数据，可能已过期" : ""}
              <button disabled={busy} onClick={refresh}>
                重试
              </button>
            </p>
          )}
          <div className="summaryRow">
            {snap && (
              <div className="summary" role="status">
                <span>
                  共 <b>{snap.meta.total}</b> 只
                </span>
                {k && (
                  <span className="kpi" aria-label="全量匹配确认净值统计">
                    <span className="up">溢价 {k.premium_count}</span>
                    <span className="bar">
                      <i
                        style={{
                          width:
                            (100 * k.premium_count) / (snap.meta.total || 1) +
                            "%",
                        }}
                      />
                      <i
                        style={{
                          marginLeft: "auto",
                          width:
                            (100 * k.discount_count) / (snap.meta.total || 1) +
                            "%",
                        }}
                      />
                    </span>
                    <span className="down">折价 {k.discount_count}</span>平价{" "}
                    {k.flat_count}　均值 {pct(k.avg_premium_rate)}
                  </span>
                )}
              </div>
            )}
            <div className="view">
              <button onClick={() => layout(!cards)}>
                {cards ? "切换表格" : "切换卡片"}
              </button>
              <button onClick={() => edit(true)}>指标设置</button>
              {cards && (
                <>
                  <select
                    aria-label="排序指标"
                    value={q.sort}
                    onChange={(e) => update({ sort: e.target.value })}
                  >
                    {cols
                      .filter(([key]) => sortable(key))
                      .map(([key, label]) => (
                        <option key={key} value={key}>
                          {label}
                        </option>
                      ))}
                    <option value="code">代码</option>
                  </select>
                  <button onClick={() => sort(q.sort)}>
                    {q.order === "asc" ? <ArrowUp /> : <ArrowDown />}
                    {q.order === "asc" ? "升序" : "降序"}
                  </button>
                </>
              )}
            </div>
          </div>
          {cards ? (
            <div aria-busy={busy}>
              {snap?.rows.map((f) => (
                <Card
                  key={f.code}
                  f={f}
                  estimated={estimated}
                  columns={columns}
                  star={star(f)}
                  show={() => show(f)}
                />
              ))}
            </div>
          ) : (
            <div
              className="grid"
              role="region"
              aria-label="可横向滚动的行情表"
              tabIndex={0}
              aria-busy={busy}
            >
              <table className="market">
                <thead>
                  <tr>
                    <th aria-label="自选" />
                    {cols.map(([key, label]) => (
                      <th
                        key={key}
                        aria-sort={
                          q.sort === key
                            ? q.order === "asc"
                              ? "ascending"
                              : "descending"
                            : undefined
                        }
                      >
                        {sortable(key) ? (
                          <button onClick={() => sort(key)}>
                            {label}
                            {q.sort !== key ? (
                              <ArrowUpDown />
                            ) : q.order === "asc" ? (
                              <ArrowUp />
                            ) : (
                              <ArrowDown />
                            )}
                          </button>
                        ) : (
                          label
                        )}
                      </th>
                    ))}
                  </tr>
                </thead>
                <tbody>
                  {snap?.rows.map((f) => (
                    <tr key={f.code}>
                      <td>{star(f)}</td>
                      <td>
                        <button className="name" onClick={() => show(f)}>
                          {f.name}
                          <small>
                            {f.code} {f.market} {cross(f) && "跨境"}{" "}
                            {f.is_suspended && "停牌"}
                          </small>
                        </button>
                      </td>
                      <td>
                        <strong className={tone(f[premium])}>
                          {pct(f[premium])}
                        </strong>
                      </td>
                      {columns.map((c) => (
                        <td key={c}>{metric(f, c, estimated)}</td>
                      ))}
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
          {!snap?.rows.length && (
            <div className="empty" role="status">
              <ChartNoAxesCombined />
              {busy
                ? "正在读取行情…"
                : warning
                  ? "暂无可用行情"
                  : fav && !a.codes?.length
                    ? a.codes
                      ? "点亮基金旁的星标，添加自选"
                      : "暂时无法读取自选"
                    : q.search || filtersOn
                      ? "没有符合条件的基金"
                      : "暂无行情数据"}
              {!busy && (q.search || filtersOn) && (
                <button onClick={clear}>清除筛选</button>
              )}
              {fav && !a.codes?.length && <a href="#/lof">浏览基金</a>}
            </div>
          )}
          {snap && (
            <div className="pager">
              <select
                aria-label="每页条数"
                value={q.size}
                onChange={(e) => update({ size: +e.target.value })}
              >
                {[...new Set([20, 50, 100, q.size])].map((n) => (
                  <option value={n} key={n}>
                    {n} 条 / 页
                  </option>
                ))}
              </select>
              <button
                disabled={q.page <= 1}
                onClick={() => update({ page: 1 })}
              >
                首页
              </button>
              <button
                aria-label="上一页"
                disabled={q.page <= 1}
                onClick={() => update({ page: q.page - 1 })}
              >
                <ChevronLeft />
              </button>
              {q.page} / {pages}
              <button
                aria-label="下一页"
                disabled={q.page >= pages}
                onClick={() => update({ page: q.page + 1 })}
              >
                <ChevronRight />
              </button>
              <button
                disabled={q.page >= pages}
                onClick={() => update({ page: pages })}
              >
                末页
              </button>
            </div>
          )}
        </section>
        <footer>数据仅供参考，不构成投资建议。{terms}</footer>
      </main>
      {!ready ? (
        <Modal title="欢迎使用金快查">
          <p>
            查看 LOF 与 ETF
            折溢价，追踪自选基金。行情可能有延迟，估算净值与实际公布的净值可能不同。
          </p>
          <p>数据仅供参考，不构成投资建议。继续前请阅读 {terms}。</p>
          <button
            className="primary"
            onClick={() => {
              try {
                sessionStorage.setItem("jkc_next_agreed", "yes");
              } catch {}
              accept(true);
            }}
          >
            同意并进入
          </button>
        </Modal>
      ) : editing ? (
        <Columns
          selected={columns}
          auth={a.auth}
          fail={a.fail}
          close={() => edit(false)}
          apply={(v) => {
            configure(v);
            update({ sort: premium });
          }}
        />
      ) : login ? (
        a.auth ? (
          <Profile account={a} close={close} apply={apply} />
        ) : (
          <Login account={a} close={close} />
        )
      ) : (
        detail && (
          <Detail
            row={detail}
            estimated={estimated}
            close={() => show(undefined)}
            star={star(detail)}
          />
        )
      )}
    </>
  );
}
createRoot(document.getElementById("root")!).render(<App />);

if (import.meta.env.PROD && "serviceWorker" in navigator)
  window.addEventListener("load", () => {
    navigator.serviceWorker.register(workerURL, { scope: "/" }).catch(() => {});
  });
