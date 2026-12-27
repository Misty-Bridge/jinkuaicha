import { fallback, ClosingError, type Result } from "./closing";
import { Failure } from "./api";
declare const __CLOSING_PIN__: string;
async function quotes(
  query: string,
  signal: AbortSignal,
  subset?: string[],
): Promise<Result> {
  try {
    return await list(query, signal, subset);
  } catch (e) {
    if (
      !__CLOSING_PIN__ ||
      signal.aborted ||
      (e instanceof DOMException && e.name === "AbortError") ||
      (e instanceof Failure &&
        e.status >= 400 &&
        e.status < 500 &&
        e.status !== 404)
    )
      throw e;
    return fallback(query, __CLOSING_PIN__, signal, subset);
  }
}
import workerURL from "./sw.ts?worker&url";
import { Columns, guestPreferences, labels, readColumns } from "./columns";
import { Card, metric, Dates } from "./cards";
import {
  Component,
  type ComponentProps,
  type ReactNode,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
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
  publicMarket,
  invalidatePages,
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
  MarketAccount,
  Modal,
  Profile,
  settings,
  terms,
  useAccount,
  useMarketFavorites,
  type Settings,
} from "./account";
type DetailView = typeof import("./detail").Detail;
let loadedDetail: DetailView | undefined;
function Detail(props: ComponentProps<DetailView>) {
  // Keep Escape active across the frame where the loading dialog unmounts
  // and the detail dialog has not called showModal() yet.
  const { close } = props;
  useLayoutEffect(() => {
    function dismiss(event: KeyboardEvent) {
      if (event.key !== "Escape" || event.isComposing || event.defaultPrevented)
        return;
      event.preventDefault();
      close();
    }
    window.addEventListener("keydown", dismiss, true);
    return () => window.removeEventListener("keydown", dismiss, true);
  }, [close]);
  const [View, setView] = useState(() => loadedDetail);
  const [failed, setFailed] = useState(false);
  useEffect(() => {
    if (View) return;
    let active = true;
    void import("./detail").then(
      ({ Detail }) => {
        loadedDetail = Detail;
        if (active) setView(() => Detail);
      },
      () => {
        if (active) setFailed(true);
      },
    );
    return () => {
      active = false;
    };
  }, [View]);
  if (View) return <View {...props} />;
  return (
    <Modal title={failed ? "详情暂时无法打开" : "加载详情"} close={props.close}>
      <p>{failed ? "请检查网络，刷新页面后重试。" : "正在加载…"}</p>
    </Modal>
  );
}
class DetailBoundary extends Component<{
  close: () => void;
  children: ReactNode;
}> {
  state = { failed: false };
  static getDerivedStateFromError() {
    return { failed: true };
  }
  render() {
    return this.state.failed ? (
      <Modal title="详情暂时无法打开" close={this.props.close}>
        <p>请检查网络，刷新页面后重试。</p>
      </Modal>
    ) : (
      this.props.children
    );
  }
}
import "./style.css";
import "./classic.css";
import { Classic, ClassicWelcome } from "./classic";
if (publicMarket) document.body.classList.add("classicSite");
function isLanding() {
  return (
    publicMarket && !["#/lof", "#/etf", "#/favorites"].includes(location.hash)
  );
}
function initialColumns() {
  const saved = guestPreferences();
  if (publicMarket && !saved)
    return [
      "close",
      "nav",
      "avg_premium_3d",
      "amount",
      "change_pct",
      "turnover_rate",
    ] as ReturnType<typeof readColumns>;
  return readColumns(saved);
}
const pollMs = 300_000;
// Sample once for the lifetime of this public page, never on a rerender.
const pollOffset = publicMarket
  ? 20_000 + Math.floor(Math.random() * 25_001)
  : 0;
const pollSlot = (time: number) => Math.floor((time - pollOffset) / pollMs);
let agreed = false;
if (!publicMarket) {
  try {
    localStorage.removeItem("sb_remember_pwd");
  } catch {}
}
const useSiteAccount = publicMarket ? useMarketFavorites : useAccount;
function accountRoute() {
  return publicMarket
    ? location.hash === "#/account" || location.hash === "#/admin"
    : /^#\/(verify|reset)$/.test(location.hash);
}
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
  size: publicMarket ? 20 : 50,
  sort: "premium_rate",
  order: "desc",
  search: "",
  premium_min: "",
  premium_max: "",
  amount_min: "",
  amount_max: "",
  turnover_min: "",
  fund_type: "",
  show_suspended: false,
  show_unpurchasable: false,
  show_missing_premium: false,
  show_reference: false,
};
function App() {
  const [home, landing] = useState(isLanding);
  const [cards, layout] = useState(
    () =>
      matchMedia(publicMarket ? "(max-width:768px)" : "(max-width:680px)")
        .matches,
  );
  const [columns, configure] = useState(() => initialColumns()),
    [editing, edit] = useState(false);
  const [ready, accept] = useState(agreed),
    [board, choose] = useState(current),
    [dark, theme] = useState(false),
    [login, open] = useState(accountRoute);
  const a = useSiteAccount(ready);
  const [detail, show] = useState<Fund>(),
    [filters, expand] = useState(false),
    [wantEstimate, estimate] = useState(false);
  const [q, set] = useState(defaults),
    [search, type] = useState("");
  const [snapshot, save] = useState<Result & { scope?: string[] }>(),
    [busy, wait] = useState(true),
    [error, fail] = useState(""),
    [offline, disconnect] = useState(!navigator.onLine);
  const [tick, bump] = useState(0);
  const lastCheck = useRef(Date.now());
  const recovery = useRef(!navigator.onLine);
  const lastRefresh = useRef(-Infinity);
  const lastAuto = useRef(-Infinity);
  function refresh() {
    recovery.current = !navigator.onLine;
    lastCheck.current = Date.now();
    lastRefresh.current = lastCheck.current;
    invalidatePages();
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
    if (publicMarket || !a.auth) {
      update({
        size: publicMarket ? 20 : 50,
        show_suspended: false,
        show_unpurchasable: false,
        show_missing_premium: false,
      });
      theme(false);
      configure(initialColumns());
      edit(false);
      return;
    }
    configure(readColumns(null));
    edit(false);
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
    const media = matchMedia("(max-width:768px)");
    function resize() {
      layout(media.matches);
    }
    if (publicMarket) media.addEventListener("change", resize);
    function navigate() {
      if (publicMarket) {
        compose(false);
        landing(isLanding());
        edit(false);
        expand(false);
        show(undefined);
        window.scrollTo(0, 0);
      }
      if (accountRoute()) {
        if (publicMarket) {
          edit(false);
          show(undefined);
        }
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
    function suspend() {
      recovery.current = true;
      invalidatePages();
    }
    function connectivity() {
      disconnect(!navigator.onLine);
      if (!navigator.onLine) suspend();
      else if (publicMarket) resume();
      else refresh();
    }
    function resume() {
      const now = Date.now();
      if (document.hidden || !navigator.onLine) return;
      if (recovery.current || pollSlot(now) > pollSlot(lastCheck.current)) {
        // Manual/online may already have started a fresh request earlier
        // in this same second. A cached page change does not qualify.
        if (
          !recovery.current &&
          Math.floor(now / 1000) === Math.floor(lastRefresh.current / 1000)
        ) {
          lastCheck.current = now;
          return;
        }
        lastAuto.current = now;
        refresh();
      }
    }
    if (publicMarket) {
      document.addEventListener("visibilitychange", resume);
      window.addEventListener("pageshow", resume);
    }
    window.addEventListener("hashchange", navigate);
    window.addEventListener("online", connectivity);
    window.addEventListener("offline", connectivity);
    window.addEventListener("pagehide", suspend);
    // The next poll, foreground resume and reconnect share the same offset.
    let timer: number;
    function schedule() {
      timer = window.setTimeout(
        () => {
          resume();
          schedule();
        },
        pollMs - ((Date.now() - pollOffset) % pollMs),
      );
    }
    if (publicMarket) schedule();
    else
      timer = window.setInterval(() => {
        if (!document.hidden && navigator.onLine) refresh();
      }, pollMs);
    return () => {
      if (publicMarket) clearTimeout(timer);
      else clearInterval(timer);
      document.removeEventListener("visibilitychange", resume);
      window.removeEventListener("pageshow", resume);
      if (publicMarket) media.removeEventListener("change", resize);
      window.removeEventListener("hashchange", navigate);
      window.removeEventListener("online", connectivity);
      window.removeEventListener("offline", connectivity);
      window.removeEventListener("pagehide", suspend);
    };
  }, []);
  const [composing, compose] = useState(false);
  useEffect(() => {
    if (composing) return;
    const normalized = search.trim();
    if (normalized === q.search) return;
    const id = setTimeout(
      () => update({ search: normalized }),
      !normalized || /^\d{6}$/.test(normalized) ? 0 : 150,
    );
    return () => clearTimeout(id);
  }, [search, q.search, composing]);
  const fav = board === "favorites";
  const params = new URLSearchParams({
    page: String(q.page),
    size: String(q.size),
    sort: q.sort,
    order: q.order,
  });
  if (!fav) params.set("filter_mode", board);
  const subset = fav ? (a.codes ?? undefined) : undefined;
  const oversized = !!subset && subset.length > 5000;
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

  for (const key of [
    "show_suspended",
    "show_unpurchasable",
    "show_missing_premium",
  ] as const)
    if (q[key]) params.set(key, "true");
  if (publicMarket && q.show_reference) params.set("show_reference", "true");
  const query = params.toString();
  const enabled = ready && !home && !oversized && (!fav || !!subset?.length);
  const snap =
    enabled && snapshot?.query === query && snapshot.scope === subset
      ? snapshot
      : undefined;

  const closing = snap?.closing;
  const health = snap && "health" in snap ? snap.health : undefined;
  const estimated = !publicMarket && wantEstimate && !closing;
  const activeSort =
    closing && q.sort === "est_nav"
      ? "nav"
      : closing && (q.sort === "est_premium_rate" || q.sort === "aum")
        ? "premium_rate"
        : q.sort;
  useEffect(() => {
    if (!closing) return;
    const expire = () => {
      if (Date.now() >= closing.expires) {
        show(undefined);
        save(undefined);
        fail("收盘快照已过期，正在重试在线行情");
        refresh();
      }
    };
    const timer = setTimeout(expire, Math.max(0, closing.expires - Date.now()));
    document.addEventListener("visibilitychange", expire);
    return () => {
      clearTimeout(timer);
      document.removeEventListener("visibilitychange", expire);
    };
  }, [closing]);
  const k = snap?.meta.kpi;
  const pages = Math.max(1, Math.ceil((snap?.meta.total ?? 0) / q.size));
  useEffect(() => {
    if (!enabled) {
      wait(false);
      fail("");
      save(undefined);
      return;
    }
    if (publicMarket) {
      // A route or page change can start before the timer callback in the same slot.
      // Never let a pre-boundary response postpone the post-boundary check.
      const now = Date.now();
      if (pollSlot(now) > pollSlot(lastCheck.current)) invalidatePages();
      lastCheck.current = now;
    }
    const c = new AbortController();
    wait(true);
    if (!publicMarket) fail("");
    quotes(query, c.signal, subset)
      .then((r) => {
        if (c.signal.aborted) return;
        if (publicMarket) fail("");
        if (publicMarket && "health" in r) {
          show(
            (previous) =>
              previous &&
              (r.findFund(previous.code) ?? {
                code: previous.code,
                name: previous.name,
                market: previous.market,
                fund_type: previous.fund_type,
                quote_issue: r.health.unavailable.length
                  ? "所属板块暂不可用，暂无当期报价"
                  : "本批次未找到该基金，暂无当期报价",
              }),
          );
        }
        if (q.page > 1 && !r.rows.length) {
          update({ page: 1 });
          return;
        }
        if (!!r.closing !== !!closing) show(undefined);
        save({ ...r, scope: subset });
      })
      .catch((e) => {
        if (c.signal.aborted) return;
        if (e instanceof ClosingError) {
          save(undefined);
          show(undefined);
          fail(e.message);
        } else {
          if (closing) {
            save(undefined);
            show(undefined);
          }
          fail(message(e));
        }
      })
      .finally(() => {
        if (!c.signal.aborted) wait(false);
      });
    return () => c.abort();
  }, [enabled, query, tick, q.page, subset]);
  useEffect(() => {
    if (
      // Public pagination is local; a delayed prefetch could race the next poll.
      publicMarket ||
      !snap ||
      closing ||
      busy ||
      error ||
      fav ||
      offline ||
      search ||
      q.search ||
      q.page !== 1 ||
      pages < 2 ||
      q.size > 50
    )
      return;
    const connection = (
      navigator as Navigator & {
        connection?: { saveData?: boolean; effectiveType?: string };
      }
    ).connection;
    if (connection?.saveData || /2g|3g/.test(connection?.effectiveType ?? ""))
      return;
    const c = new AbortController();
    const timer = setTimeout(() => {
      if (document.hidden || !navigator.onLine) return;
      const next = new URLSearchParams(query);
      next.set("page", "2");
      void list(next.toString(), c.signal).catch(() => {
        /* Retry on navigation. */
      });
    }, 650);
    return () => {
      clearTimeout(timer);
      c.abort();
    };
  }, [
    snap,
    closing,
    busy,
    error,
    fav,
    offline,
    search,
    q.search,
    q.page,
    q.size,
    pages,
    query,
  ]);
  function star(f: Fund) {
    const on = !!a.codes?.includes(f.code);
    return (
      <button
        className={publicMarket ? "star row-star" : "star"}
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
      order: activeSort === key && q.order === "desc" ? "asc" : "desc",
    });
  }
  const cols = [
    ["name", "基金名称"],
    [
      premium,
      estimated
        ? "估算折溢价"
        : publicMarket || columns.includes("other_rate")
          ? "确认折溢价"
          : "折溢价率",
    ],
    ...columns.map((c) => [
      c === "other_nav"
        ? estimated
          ? "nav"
          : "est_nav"
        : c === "other_rate"
          ? estimated
            ? "premium_rate"
            : "est_premium_rate"
          : c === "nav"
            ? nav
            : c,
      c === "other_nav"
        ? estimated
          ? "确认净值"
          : "估算净值"
        : c === "other_rate"
          ? estimated
            ? "确认折溢价"
            : "估算折溢价"
          : c === "nav"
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
    [
      "name",
      "premium_rate",
      "close",
      "amount",
      "turnover_rate",
      "change_pct",
      "nav",
      "volume",
      ...(closing ? [] : ["aum"]),
      ...(closing || publicMarket ? [] : ["est_nav", "est_premium_rate"]),
    ].includes(key);
  function clear() {
    expand(false);
    type("");
    set({ ...defaults, size: q.size });
    estimate(false);
  }
  const filtersOn = !!(
    q.show_reference ||
    q.fund_type ||
    q.premium_min ||
    q.premium_max ||
    q.amount_min ||
    q.amount_max ||
    q.turnover_min ||
    q.show_suspended ||
    q.show_unpurchasable ||
    q.show_missing_premium
  );
  const warning = oversized
    ? "自选超过 5000 只，无法完整查询，请减少自选后重试。"
    : closing
      ? ""
      : offline
        ? "当前离线，联网后自动重试"
        : error;
  function close() {
    open(false);
    if (accountRoute())
      history.replaceState(null, "", home ? "#/" : "#/" + board);
  }
  const filterForm = filters && (
    <form
      className="filters"
      key={board + String(filtersOn) + String(q.show_suspended)}
      onSubmit={(e) => {
        e.preventDefault();
        const values = Object.fromEntries(new FormData(e.currentTarget));
        if (publicMarket) expand(false);
        update({
          ...values,
          show_suspended: !!values.show_suspended,
          show_unpurchasable: !!values.show_unpurchasable,
          show_missing_premium: !!values.show_missing_premium,
        });
      }}
    >
      {publicMarket && cards && (
        <>
          <label>
            排序指标
            <select name="sort" defaultValue={q.sort}>
              <option value="code">基金代码</option>
              {cols
                .filter(([key]) => key !== "is_suspended")
                .map(([key, title]) => (
                  <option
                    key={key}
                    value={key === "data_date" ? "trade_date" : key}
                  >
                    {key === "close" ? "场内价" : title}
                  </option>
                ))}
            </select>
          </label>
          <label>
            顺序
            <select name="order" defaultValue={q.order}>
              <option value="desc">降序</option>
              <option value="asc">升序</option>
            </select>
          </label>
          <button
            type="button"
            onClick={() => {
              expand(false);
              edit(true);
            }}
          >
            编辑指标
          </button>
        </>
      )}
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
      {(!publicMarket || !fav) && (
        <>
          <label>
            <input
              type="checkbox"
              name="show_suspended"
              defaultChecked={q.show_suspended}
            />{" "}
            显示停牌
          </label>
          <label>
            <input
              type="checkbox"
              name="show_unpurchasable"
              defaultChecked={q.show_unpurchasable}
            />{" "}
            显示暂停申购
          </label>
        </>
      )}
      {!publicMarket && (
        <label>
          <input
            type="checkbox"
            name="show_missing_premium"
            defaultChecked={q.show_missing_premium}
          />{" "}
          显示缺确认折溢价
        </label>
      )}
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
  );
  function consent() {
    try {
      sessionStorage.setItem("jkc_next_agreed", "yes");
    } catch {}
    accept(true);
  }
  return (
    <>
      {publicMarket ? (
        <Classic
          key={home ? "landing" : board}
          home={home}
          board={board}
          dark={dark}
          theme={theme}
          account={() => open(true)}
          busy={busy}
          refresh={() => {
            // A completed automatic poll may have just re-enabled the button.
            // A failed/partial refresh must remain immediately retryable.
            if (
              !error &&
              !health?.unavailable.length &&
              !health?.missing &&
              Date.now() >= lastAuto.current &&
              Date.now() - lastAuto.current < 1000
            )
              return;
            refresh();
          }}
          rows={snap?.rows ?? []}
          total={snap?.meta.total ?? 0}
          dataTime={snap?.meta.data_timestamp}
          health={health}
          includeReference={q.show_reference}
          toggleReference={() => update({ show_reference: !q.show_reference })}
          pages={pages}
          warning={warning || (!a.codes ? "无法读取本机自选，已停止写入" : "")}
          notice={a.notice}
          dismiss={() => a.say("")}
          mobile={cards}
          columns={columns}
          star={star}
          show={show}
          search={search}
          type={type}
          compose={compose}
          q={q}
          update={update}
          sort={sort}
          filtered={filtersOn}
          settings={() => expand(true)}
          edit={() => edit(true)}
          clear={clear}
          filter={
            filters ? (
              <Modal title="筛选设置" close={() => expand(false)}>
                {filterForm}
              </Modal>
            ) : null
          }
        />
      ) : (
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
                <button
                  className="outline"
                  title="前台每 5 分钟轮询一次，恢复联网时自动刷新"
                  disabled={busy}
                  onClick={refresh}
                >
                  <RefreshCw className={busy ? "spin" : ""} />
                  刷新
                </button>
              </div>
            </div>
            {closing && (
              <div className="backup" role="alert">
                <div>
                  <strong>收盘快照 · 交易日 {closing.date}</strong>
                  <p>
                    在线行情暂不可用，仅展示收盘价和确认净值。无法确认实时估值、申赎状态或历史走势。
                    {closing.excluded > 0
                      ? "已排除 " + closing.excluded + " 条缺失或过期记录。"
                      : ""}
                  </p>
                </div>
                <button disabled={busy} onClick={refresh}>
                  重试在线行情
                </button>
              </div>
            )}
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
                    onCompositionStart={() => compose(true)}
                    onCompositionEnd={() => compose(false)}
                    onChange={(e) => type(e.target.value)}
                  />
                </label>
                <div className="switch">
                  {["溢价", "折价"].map((v, i) => (
                    <button
                      key={v}
                      aria-pressed={
                        activeSort === premium &&
                        q.order === (i ? "asc" : "desc")
                      }
                      onClick={() =>
                        update({ sort: premium, order: i ? "asc" : "desc" })
                      }
                    >
                      {v}优先
                    </button>
                  ))}
                </div>
                {!publicMarket && (
                  <select
                    aria-label="净值口径"
                    disabled={!!closing}
                    value={estimated ? "est" : "nav"}
                    onChange={(e) => {
                      const est = e.target.value === "est";
                      estimate(est);
                      update({
                        sort: est ? "est_premium_rate" : "premium_rate",
                      });
                    }}
                  >
                    <option value="nav">确认净值</option>
                    <option value="est">估算净值</option>
                  </select>
                )}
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
              {filterForm}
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
                                (100 * k.premium_count) /
                                  (snap.meta.total || 1) +
                                "%",
                            }}
                          />
                          <i
                            style={{
                              marginLeft: "auto",
                              width:
                                (100 * k.discount_count) /
                                  (snap.meta.total || 1) +
                                "%",
                            }}
                          />
                        </span>
                        <span className="down">折价 {k.discount_count}</span>
                        平价 {k.flat_count}　均值 {pct(k.avg_premium_rate)}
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
                        value={activeSort}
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
                      <button onClick={() => sort(activeSort)}>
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
                              activeSort === key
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
            <footer>
              前台每 5 分钟轮询更新。数据仅供参考，不构成投资建议。{terms}
            </footer>
          </main>
        </>
      )}
      {!ready ? (
        publicMarket ? (
          <ClassicWelcome accept={consent} />
        ) : (
          <Modal title="欢迎使用金快查">
            <p>
              查看 LOF 与 ETF 折溢价，追踪自选基金。
              {publicMarket
                ? "行情可能有延迟，折溢价按确认净值计算。自选仅保存在本机。"
                : "行情可能有延迟，估算净值与实际公布的净值可能不同。"}
            </p>
            <p>数据仅供参考，不构成投资建议。继续前请阅读 {terms}。</p>
            <button className="primary" onClick={consent}>
              同意并进入
            </button>
          </Modal>
        )
      ) : editing ? (
        <Columns
          key={a.auth?.session_id ?? a.auth?.user.id ?? "guest"}
          estimated={estimated}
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
        publicMarket || !("access" in a) ? (
          <MarketAccount close={close} count={a.codes?.length} />
        ) : a.auth ? (
          <Profile
            key={a.auth.session_id ?? a.auth.user.id}
            account={a}
            close={close}
            apply={apply}
          />
        ) : (
          <Login account={a} close={close} />
        )
      ) : detail && closing ? (
        <Modal title={detail.name} close={() => show(undefined)}>
          <p>
            收盘快照 · {detail.trade_date} · {detail.code}
          </p>
          <dl>
            <div>
              <dt>收盘价</dt>
              <dd>{metric(detail, "close", false)}</dd>
            </div>
            <div>
              <dt>确认净值</dt>
              <dd>{metric(detail, "nav", false)}</dd>
            </div>
            <div>
              <dt>折溢价率</dt>
              <dd>{pct(detail.premium_rate)}</dd>
            </div>
            <div>
              <dt>成交额</dt>
              <dd>{metric(detail, "amount", false)}</dd>
            </div>
          </dl>
          <p>快照无法确认实时估值，历史走势和持仓需在线查询。</p>
          <button
            onClick={() => {
              show(undefined);
              refresh();
            }}
          >
            重试在线行情
          </button>
        </Modal>
      ) : (
        detail && (
          <DetailBoundary close={() => show(undefined)}>
            <Detail
              row={detail}
              revision={health?.revision}
              baseline={health?.baseline}
              listWarning={publicMarket ? warning : undefined}
              estimated={estimated}
              close={() => show(undefined)}
              star={star(detail)}
            />
          </DetailBoundary>
        )
      )}
    </>
  );
}
createRoot(document.getElementById("root")!).render(<App />);

if (import.meta.env.PROD && "serviceWorker" in navigator)
  window.addEventListener("load", () => {
    navigator.serviceWorker
      .register(workerURL, { scope: "/", updateViaCache: "none" })
      .catch(() => {});
  });
