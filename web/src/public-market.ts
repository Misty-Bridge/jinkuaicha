import { z } from "zod";
import {
  Failure,
  VersionError,
  fund,
  priceDay,
  type Fund,
  type MarketHealth,
} from "./api";

// Deliberately no caller-supplied URL, headers, search terms or account identifiers.
const origin = "https://api.jinkuaicha.com/api/v1/funds";
const allowed = new Set([
  "https://www.jinkuaicha.com",
  "https://jinkuaicha.com",
]);
const detail = /^\/\d{6}(?:\/chart\?days=(?:7|30|90|180|365)|\/holdings)?$/;
const envelope = z.object({
  code: z.literal(0),
  data: z.unknown(),
  meta: z.unknown().optional(),
});
async function get(suffix: string, signal?: AbortSignal) {
  if (!allowed.has(location.origin)) throw new Failure(403);
  const timeout = AbortSignal.timeout(15000);
  const r = await fetch(origin + suffix, {
    method: "GET",
    credentials: "omit",
    redirect: "error",
    referrerPolicy: "no-referrer",
    mode: "cors",
    cache: "no-store",
    headers: { Accept: "application/json" },
    signal: signal ? AbortSignal.any([signal, timeout]) : timeout,
  });
  if (r.status !== 200) throw new Failure(r.ok ? 502 : r.status);
  if (!/^application\/json(?:;|$)/i.test(r.headers.get("content-type") ?? ""))
    throw new Failure(502);
  return envelope.parse(await r.json());
}

const calendarDate = z.string().date();
const timestamp = z.string().datetime({ offset: true });
function day(value: unknown) {
  return typeof value === "string" && calendarDate.safeParse(value).success
    ? value
    : null;
}
function instant(value: unknown) {
  return typeof value === "string" &&
    timestamp.safeParse(value).success &&
    Number.isFinite(Date.parse(value))
    ? value
    : null;
}
function shanghaiDay(value: string) {
  return new Date(Date.parse(value) + 8 * 3600000).toISOString().slice(0, 10);
}
const numeric = z
  .object({
    price: z.number().nullish(),
    close: z.number().nullish(),
    nav: z.number().nullish(),
  })
  .passthrough();
function validQuote(value: unknown, baseline?: string | null, chart = false) {
  const item = numeric.parse(value);
  const priceDate = day(
    chart
      ? item.date
      : "price_date" in item
        ? item.price_date
        : item.trade_date,
  );
  const navDate = day(item.nav_date);
  item.price_date = priceDate;
  item.nav_date = navDate;
  const quotedAt = instant(item.price_time);
  const badTime =
    item.price_time != null &&
    (!quotedAt || shanghaiDay(quotedAt) !== priceDate);
  item.price_time = badTime ? null : quotedAt;
  if (
    !day(item.latest_nav_date) ||
    typeof item.latest_nav !== "number" ||
    item.latest_nav <= 0
  ) {
    item.latest_nav_date = null;
    item.latest_nav = null;
  }
  if (
    item.status_unknown === true ||
    item.suspension_status === "unknown" ||
    (item.is_suspended === false &&
      item.status_unknown !== false &&
      !item.suspension_status)
  )
    item.is_suspended = null;
  if (!(Number(item.close) > 0)) item.close = null;
  if (!(Number(item.nav) > 0)) item.nav = null;
  if (!(Number(item.price) > 0)) {
    item.price = null;
  }
  let issue = "";
  const rate = item.premium_rate;
  if (!item.price || !item.nav) issue = "缺价格或净值";
  else if (!priceDate || !navDate) issue = "日期未知";
  else if (badTime) issue = "报价时间待核";
  else if (navDate > priceDate) issue = "净值日晚于价格日";
  else if (typeof rate !== "number") issue = "缺折溢价";
  else if (Math.abs((item.price / item.nav - 1) * 100 - rate) > 0.00500001)
    issue = "折溢价待核";
  if (baseline && priceDate && priceDate < baseline)
    issue = issue ? "旧价 · " + issue : "旧价";
  else if (baseline && priceDate && priceDate > baseline) issue = "价格日待核";
  else if (!issue && baseline === null) issue = "基准日未知";
  if ((!issue || issue === "缺折溢价") && item.is_stale === true)
    issue = "非当期报价";
  if (issue) {
    item.premium_rate = null;
    item.profit_premium_rate = null;
  }
  item.quote_issue = issue || null;
  // Legacy estimates lack a verifiable generation date or provenance.
  for (const key of Object.keys(item))
    if (key.startsWith("est_")) delete item[key];
  return item;
}
export async function readDetail(path: string, signal?: AbortSignal) {
  if (!path.startsWith("funds/") || !detail.test(path.slice(5)))
    throw new Failure(403);
  const r = await get(path.slice(5), signal);
  if (path.length === 12) {
    const meta = z
      .object({ latest_trading_date: z.string().nullish() })
      .safeParse(r.meta);
    const item = validQuote(
      r.data,
      meta.success && meta.data.latest_trading_date
        ? day(meta.data.latest_trading_date)
        : undefined,
    );
    if (item.code !== path.slice(6)) throw new Failure(502);
    r.data = item;
  } else if (path.includes("/chart?")) {
    if (!Array.isArray(r.data)) throw new Failure(502);
    r.data = r.data.map((v) => validQuote(v, undefined, true));
  }
  // Detail responses can carry timing metadata without list pagination.
  return { code: r.code, data: r.data };
}

const metadata = z.object({
  page: z.literal(1),
  size: z.number().int().positive(),
  total: z.number().int().positive(),
  total_pages: z.literal(1),
  data_timestamp: z.string().nullish(),
  generated_at: z.string().nullish(),
  source_time: z.string().nullish(),
  latest_trading_date: z.string().nullish(),
  data_type: z.string().nullish(),
  realtime_available: z.boolean().optional(),
});
type Board = "lof" | "etf";
// Invalidation expires the fetch, never the last accepted version.
const latest = new Map<
  Board,
  {
    day: string | null;
    generated: number | null;
    source: number | null;
    count: number;
    current: Set<string>;
  }
>();
let revision = 0;
async function download(mode: Board, signal: AbortSignal) {
  const size = mode === "lof" ? 600 : 2400;
  const raw = await get(
    "?page=1&size=" + size + "&filter_mode=" + mode,
    signal,
  );
  const meta = metadata.parse(raw.meta);
  if (
    !Array.isArray(raw.data) ||
    raw.data.length !== meta.total ||
    meta.total > size
  )
    throw new Failure(502);
  const baseline = day(meta.latest_trading_date);
  const generatedAt = instant(meta.generated_at ?? meta.data_timestamp);
  const generated = generatedAt ? Date.parse(generatedAt) : null;
  const sourceTime = instant(meta.source_time);
  const source = sourceTime ? Date.parse(sourceTime) : null;
  const prev = latest.get(mode);
  if (
    meta.source_time != null &&
    (!sourceTime || !baseline || shanghaiDay(sourceTime) !== baseline)
  )
    throw new VersionError("来源时间与交易日不符，已拒收");
  if (prev && prev.count > meta.total)
    throw new VersionError("板块记录减少，完整性待核，已拒收");
  if (
    (prev?.day && (!baseline || baseline < prev.day)) ||
    (prev?.source != null && source != null && source < prev.source) ||
    (prev?.generated != null &&
      (generated == null || generated < prev.generated))
  )
    throw new VersionError("行情版本倒退，已拒收");
  const rows = fund.array().parse(raw.data.map((v) => validQuote(v, baseline)));
  if (new Set(rows.map((f) => f.code)).size !== rows.length)
    throw new Failure(502);
  // A committed daily close can outlive the live quote cache (weekends and
  // pre-open). Only accept that transition with dated closing evidence.
  const closeAt = baseline ? Date.parse(baseline + "T15:00:00+08:00") : null;
  const current = new Set(
    rows
      .filter((r) => !!baseline && priceDay(r) === baseline && r.price != null)
      .map((r) => r.code),
  );
  const archived =
    source === null &&
    closeAt !== null &&
    generated !== null &&
    generated >= closeAt &&
    meta.data_type === "closing" &&
    meta.realtime_available === false &&
    (!prev ||
      prev.day !== baseline ||
      [...prev.current].every((code) => current.has(code))) &&
    rows.some(
      (r) =>
        priceDay(r) === baseline &&
        r.trade_date === baseline &&
        r.price != null &&
        !r.quote_issue,
    ) &&
    rows.every(
      (r) =>
        !r.price_time &&
        (priceDay(r) !== baseline || r.trade_date === baseline),
    );
  if (prev?.source != null && source === null && !archived)
    throw new VersionError(
      "行情缺少来源时点，无法排除倒退，已拒收，请勿将旧价视为当期报价",
    );
  signal.throwIfAborted();
  latest.set(mode, {
    day: baseline,
    current,
    count: meta.total,
    generated: generated ?? (prev?.day === baseline ? prev.generated : null),
    source: source ?? (archived ? Math.max(closeAt!, prev?.source ?? 0) : null),
  });
  return {
    rows,
    meta: {
      ...meta,
      latest_trading_date: baseline,
      data_timestamp: generatedAt,
      source_time: sourceTime,
    },
    revision: ++revision,
    checked: Date.now(),
    at: new Date().toLocaleTimeString("zh-CN", { hour12: false }),
  };
}

type Snapshot = Awaited<ReturnType<typeof download>>;
const boards = new Map<
  Board,
  { pending: Promise<Snapshot>; controller: AbortController; expires: number }
>();
export function invalidate() {
  for (const b of boards.values()) b.controller.abort();
  boards.clear();
}
// Only the two public boards are ever retained. Reuse their in-flight fetch
// across rapid filter changes, independently of the caller's lifetime.
function board(mode: Board) {
  const existing = boards.get(mode);
  if (existing && existing.expires > Date.now()) return existing.pending;
  const controller = new AbortController();
  const pending = download(mode, controller.signal).catch((e) => {
    if (boards.get(mode)?.controller === controller) boards.delete(mode);
    throw e;
  });
  boards.set(mode, { pending, controller, expires: Date.now() + 30000 });
  return pending;
}

export async function listPublic(
  query: string,
  signal: AbortSignal,
  subset?: string[],
) {
  signal.throwIfAborted();
  const p = new URLSearchParams(query),
    mode = p.get("filter_mode");
  const size = Number(p.get("size")),
    index = Number(p.get("page"));
  if (
    !Number.isSafeInteger(size) ||
    size < 1 ||
    // The public adapter already holds the entire board. No larger API request.
    size > 200 ||
    !Number.isSafeInteger(index) ||
    index < 1
  )
    throw new Failure(422);
  if (subset && (!subset.length || subset.length > 5000))
    throw new Failure(422);
  if (!subset && mode !== "lof" && mode !== "etf") throw new Failure(422);
  const sources = subset ? (["lof", "etf"] as const) : [mode as Board];
  const results = await Promise.allSettled(sources.map(board));
  signal.throwIfAborted();
  const unavailable: string[] = [];
  const snapshots: Snapshot[] = [];
  results.forEach((result, i) => {
    if (result.status === "fulfilled") snapshots.push(result.value);
    else unavailable.push(sources[i]!.toUpperCase());
  });
  if (!snapshots.length) throw (results[0] as PromiseRejectedResult).reason;
  const [a, b] = [snapshots[0]!, snapshots[1]];
  const allowedCodes = subset ? new Set(subset) : undefined;
  const merged = b
    ? [...new Map([...a.rows, ...b.rows].map((r) => [r.code, r])).values()]
    : a.rows;
  const source = allowedCodes
    ? merged.filter((r) => allowedCodes.has(r.code))
    : merged;
  const includeReference = !!subset || p.get("show_reference") === "true";
  const eligible = source.filter((r) => {
    if (subset) return true;
    if (r.quote_issue) return includeReference;
    return (
      (p.get("show_unpurchasable") === "true" ||
        (r.can_purchase !== false && r.purchase_status !== "suspended")) &&
      (p.get("show_suspended") === "true" || !r.is_suspended)
    );
  });
  const health: MarketHealth = {
    received: source.length,
    reference: source.filter((r) => !!r.quote_issue).length,
    excluded: source.length - eligible.length,
    unknown: source.filter((r) => r.is_suspended == null).length,
    unavailable,
    missing: allowedCodes ? allowedCodes.size - source.length : 0,
    checked: Math.min(...snapshots.map((s) => s.checked)),
    revision: Math.max(...snapshots.map((s) => s.revision)),
    sourceTime: b ? null : a.meta.source_time,
    baseline:
      !b || a.meta.latest_trading_date === b.meta.latest_trading_date
        ? a.meta.latest_trading_date
        : null,
  };
  const term = (p.get("search") ?? "").trim().toLowerCase(),
    type = p.get("fund_type");
  function bound(key: string, value?: number | null) {
    if (!p.has(key)) return true;
    const limit = Number(p.get(key));
    return (
      value != null && (key.endsWith("_min") ? value >= limit : value <= limit)
    );
  }
  const rows = eligible.filter(
    (r) =>
      (!term || r.code.includes(term) || r.name.toLowerCase().includes(term)) &&
      (!type || r.fund_type === type) &&
      bound("amount_min", r.amount) &&
      bound("amount_max", r.amount) &&
      bound("turnover_min", r.turnover_rate) &&
      bound("premium_min", r.premium_rate) &&
      bound("premium_max", r.premium_rate),
  );
  const sort = p.get("sort") ?? "premium_rate";
  const key = (
    sort === "est_nav"
      ? "nav"
      : sort === "est_premium_rate"
        ? "premium_rate"
        : sort === "close"
          ? "price"
          : sort
  ) as keyof Fund;
  const sign = p.get("order") === "asc" ? 1 : -1;
  rows.sort((x, y) => {
    if (!!x.quote_issue !== !!y.quote_issue) return x.quote_issue ? 1 : -1;
    const u = key === "trade_date" ? priceDay(x) : x[key],
      v = key === "trade_date" ? priceDay(y) : y[key];
    if (u == null && v != null) return 1;
    if (v == null && u != null) return -1;
    if (typeof u === "number" && typeof v === "number" && u !== v)
      return sign * (u - v);
    if (typeof u === "string" && typeof v === "string" && u !== v)
      return sign * u.localeCompare(v, "zh-CN");
    return x.code.localeCompare(y.code);
  });
  const rates = rows
    .filter((r) => !r.quote_issue)
    .map((r) => r.premium_rate)
    .filter((n): n is number => n != null);
  const start = (index - 1) * size;
  const hasA =
    !allowedCodes || a.rows.some((row) => allowedCodes.has(row.code));
  const hasB =
    b && allowedCodes && b.rows.some((row) => allowedCodes.has(row.code));
  const single = hasA ? (hasB ? undefined : a) : hasB ? b : undefined;
  // A combined list has no single authoritative publication time.
  const meta = single?.meta;
  const data_timestamp = meta?.data_timestamp ?? null;
  const latest_trading_date =
    meta?.latest_trading_date ??
    (hasA && hasB && a.meta.latest_trading_date === b?.meta.latest_trading_date
      ? a.meta.latest_trading_date
      : null);
  const data_type = meta?.data_type ?? null;
  const realtime_available = meta?.realtime_available ?? false;
  return {
    // Detail follows this validated batch even outside the current page.
    findFund: (code: string) => merged.find((row) => row.code === code),
    rows: rows.slice(start, start + size),
    health,
    query,
    at: single?.at ?? "",
    meta: {
      total: rows.length,
      data_type,
      data_timestamp,
      latest_trading_date,
      realtime_available,
      kpi: {
        premium_count: rates.filter((x) => x > 0).length,
        discount_count: rates.filter((x) => x < 0).length,
        flat_count: rates.filter((x) => x === 0).length,
        avg_premium_rate: rates.length
          ? rates.reduce((x, y) => x + y, 0) / rates.length
          : null,
      },
    },
  };
}
