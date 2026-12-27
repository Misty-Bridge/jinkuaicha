import { z } from "zod";
import { Failure, fund, type Fund } from "./api";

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

const numeric = z
  .object({
    price: z.number().nullish(),
    close: z.number().nullish(),
    nav: z.number().nullish(),
  })
  .passthrough();
function validQuote(value: unknown) {
  const item = numeric.parse(value);
  if (!(Number(item.close) > 0)) item.close = null;
  if (!(Number(item.nav) > 0)) item.nav = null;
  if (!(Number(item.price) > 0)) {
    item.price = null;
  }
  if (!item.price || !item.nav) {
    item.premium_rate = null;
    item.profit_premium_rate = null;
  }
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
    const item = validQuote(r.data);
    if (item.code !== path.slice(6)) throw new Failure(502);
    r.data = item;
  } else if (path.includes("/chart?")) {
    if (!Array.isArray(r.data)) throw new Failure(502);
    r.data = r.data.map(validQuote);
  }
  return r;
}

const metadata = z.object({
  page: z.literal(1),
  size: z.number().int().positive(),
  total: z.number().int().positive(),
  total_pages: z.literal(1),
  data_timestamp: z.string().nullish(),
  latest_trading_date: z.string().nullish(),
  data_type: z.string().nullish(),
  realtime_available: z.boolean().optional(),
});
type Board = "lof" | "etf";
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
  const rows = fund.array().parse(raw.data.map(validQuote));
  if (new Set(rows.map((f) => f.code)).size !== rows.length)
    throw new Failure(502);
  signal.throwIfAborted();
  return {
    rows,
    meta,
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
  const [a, b] = subset
    ? await Promise.all([board("lof"), board("etf")])
    : [await board(mode as Board)];
  signal.throwIfAborted();
  const allowedCodes = subset ? new Set(subset) : undefined;
  const source = b
    ? [...new Map([...a.rows, ...b.rows].map((r) => [r.code, r])).values()]
    : a.rows;
  const term = (p.get("search") ?? "").trim().toLowerCase(),
    type = p.get("fund_type");
  function bound(key: string, value?: number | null) {
    if (!p.has(key)) return true;
    const limit = Number(p.get(key));
    return (
      value != null && (key.endsWith("_min") ? value >= limit : value <= limit)
    );
  }
  const rows = source.filter(
    (r) =>
      (!allowedCodes || allowedCodes.has(r.code)) &&
      (!term || r.code.includes(term) || r.name.toLowerCase().includes(term)) &&
      (!type || r.fund_type === type) &&
      (p.get("show_missing_premium") === "true" || r.premium_rate != null) &&
      (p.get("show_unpurchasable") === "true" || r.can_purchase !== false) &&
      (p.get("show_suspended") === "true" || !r.is_suspended) &&
      bound("amount_min", r.filter_amount ?? r.amount) &&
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
    const u = x[key],
      v = y[key];
    if (u == null && v != null) return 1;
    if (v == null && u != null) return -1;
    if (typeof u === "number" && typeof v === "number" && u !== v)
      return sign * (u - v);
    if (typeof u === "string" && typeof v === "string" && u !== v)
      return sign * u.localeCompare(v, "zh-CN");
    return x.code.localeCompare(y.code);
  });
  const rates = rows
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
    rows: rows.slice(start, start + size),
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
