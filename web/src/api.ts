import { z } from "zod";
const num = z.number().nullish(),
  str = z.string().nullish();
export const code = z.string().regex(/^\d{6}$/);
export const fund = z.object({
  code,
  name: z.string(),
  fund_type: str,
  market: str,
  trade_date: str,
  price_date: str,
  price_time: str,
  latest_nav: num,
  latest_nav_date: str,
  quote_issue: str,
  is_stale: z.boolean().nullish(),
  can_redeem: z.boolean().nullish(),
  nav_date: str,
  est_nav_time: str,
  price: num,
  nav: num,
  est_nav: num,
  premium_rate: num,
  est_premium_rate: num,
  avg_premium_3d: num,
  change_pct: num,
  amount: num,
  filter_amount: num,
  change_amount: num,
  aum: num,
  on_exchange_shares: num,
  turnover_rate: num,
  volume: num,
  purchase_status: str,
  suspension_status: str,
  is_suspended: z.boolean().nullish(),
  can_purchase: z.boolean().nullish(),
});
export type Fund = z.infer<typeof fund>;
export function priceDay(f: Fund) {
  return f.price_date === undefined ? f.trade_date : f.price_date;
}
export function marketState(f: Fund) {
  return f.is_suspended === true
    ? "停牌"
    : f.is_suspended === false
      ? "未停牌"
      : "场内状态未知";
}
export function purchaseState(f: Fund) {
  if (f.can_purchase === false || f.purchase_status === "suspended")
    return "暂停申购";
  if (f.purchase_status === "restricted")
    return f.can_purchase === true ? "限额申购" : "申购限额待核";
  if (f.can_purchase === true && f.purchase_status === "open")
    return "开放申购";
  return "申购状态未知";
}
export function quoteNote(f: Fund) {
  const day = priceDay(f);
  return (
    f.quote_issue ||
    (day && f.nav_date && f.nav_date < day ? "净值披露滞后" : "")
  );
}
export type MarketHealth = {
  received: number;
  reference: number;
  excluded: number;
  unknown: number;
  unavailable: string[];
  missing: number;
  checked: number;
  revision: number;
  sourceTime: string | null;
  baseline: string | null;
};
export const session = z
  .object({
    token: z.string().min(1).optional(),
    session_id: z.string().uuid().optional(),
    expires_at: z.string().datetime({ offset: true }),
    user: z.object({
      id: z.string(),
      email: z.string(),
      nickname: str,
      role: z.string().optional(),
    }),
  })
  .refine((s) => !!s.token !== !!s.session_id);
export type Session = z.infer<typeof session>;
export function credentialsFor(auth: Session): Record<string, string> {
  return auth.session_id
    ? { "X-JKC-Session": auth.session_id }
    : { Authorization: "Bearer " + auth.token };
}
export class Failure extends Error {
  constructor(public status: number) {
    super(
      (
        {
          401: "登录已失效，请重新登录",
          403: "当前无权执行此操作",
          404: "暂无对应数据",
          409: "操作冲突，请核对后重试",
          429: "请求过于频繁，请稍后再试",
          502: "服务响应异常，请稍后重试",
          503: "服务暂不可用，请稍后重试",
          400: "请检查输入内容",
          422: "请检查输入内容",
        } as Record<number, string>
      )[status] ?? "请求失败，请稍后重试",
    );
  }
}
export class VersionError extends Error {}
export function message(e: unknown) {
  return !navigator.onLine
    ? "网络已断开，请联网后重试"
    : e instanceof Failure || e instanceof VersionError
      ? e.message
      : e instanceof z.ZodError || e instanceof SyntaxError
        ? "返回数据格式异常，请重试"
        : e instanceof DOMException && e.name === "TimeoutError"
          ? "请求超时，请重试"
          : "无法连接服务，请检查网络";
}
const envelope = z.object({
  code: z.number(),
  data: z.unknown(),
  meta: z
    .object({
      generated_at: str,
      kpi: z
        .object({
          premium_count: z.number(),
          discount_count: z.number(),
          flat_count: z.number(),
          avg_premium_rate: num,
        })
        .nullish(),
      data_timestamp: str,
      latest_trading_date: str,
      data_type: str,
      realtime_available: z.boolean().optional(),
      total: z.number().int().nonnegative(),
    })
    .optional(),
});
declare const __PUBLIC_MARKET__: boolean;
export const publicMarket =
  typeof __PUBLIC_MARKET__ !== "undefined" && __PUBLIC_MARKET__;
let clearPublic: (() => void) | undefined;
export const base = "/api/v1/";
export async function request(
  path: string,
  options: {
    method?: "POST" | "DELETE" | "PUT" | "PATCH";
    body?: object;
    auth?: Session;
    signal?: AbortSignal;
  } = {},
) {
  const { method, body, auth, signal } = options;
  if (publicMarket) {
    if (method !== undefined || body !== undefined || auth !== undefined)
      throw new Failure(403);
    if (path === "auth/capabilities")
      return envelope.parse({
        code: 0,
        data: {
          mode: "off",
          registration: false,
          recovery: false,
          avatars: false,
          management: false,
          rules: false,
        },
      });
    const legacy = await import("./public-market");
    return envelope.parse(await legacy.readDetail(path, signal));
  }
  const timeout = AbortSignal.timeout(15000);
  const res = await fetch(base + path, {
    method,
    cache: "no-store",
    mode: "same-origin",
    credentials:
      path === "auth/capabilities"
        ? "omit"
        : auth?.session_id || path.startsWith("auth/")
          ? "same-origin"
          : "omit",
    redirect: "error",
    headers: {
      Accept: "application/json",
      ...(body && { "Content-Type": "application/json" }),
      ...(auth && credentialsFor(auth)),
    },
    body: body && JSON.stringify(body),
    signal: signal ? AbortSignal.any([timeout, signal]) : timeout,
  });
  if (!res.ok) throw new Failure(res.status);
  if (
    !res.headers
      .get("content-type")
      ?.toLowerCase()
      .startsWith("application/json")
  )
    throw new SyntaxError();
  const data = envelope.parse(await res.json());
  if (data.code !== 0) throw new Failure(data.code);
  return data;
}
export type Board = "lof" | "etf" | "favorites";
async function fetchPage(
  query: string,
  signal: AbortSignal,
  subset?: string[],
) {
  const params = new URLSearchParams(query);
  const body: Record<string, unknown> = {};
  if (subset) {
    if (!subset.length || subset.length > 5000) throw new Failure(422);
    body.codes = subset;
    for (const [key, value] of params)
      body[key] = [
        "show_suspended",
        "show_unpurchasable",
        "show_missing_premium",
      ].includes(key)
        ? value === "true"
        : [
              "page",
              "size",
              "amount_min",
              "amount_max",
              "turnover_min",
              "premium_max",
              "premium_min",
            ].includes(key)
          ? Number(value)
          : value;
  }
  const { data, meta } = subset
    ? await request("funds/query", { method: "POST", body, signal })
    : await request("funds?" + query, { signal });
  const rows = fund.array().parse(data);
  if (!meta || rows.length > meta.total || rows.length > 100)
    throw new Failure(502);
  if (subset && rows.some((r) => !subset.includes(r.code)))
    throw new Failure(502);
  return {
    rows,
    meta,
    query,
    at: new Date().toLocaleTimeString("zh-CN", { hour12: false }),
  };
}
export async function watchlist(auth: Session) {
  return z
    .array(z.object({ fund_code: code }))
    .parse((await request("watchlist", { auth })).data)
    .map((item) => item.fund_code);
}
export async function changeWatch(
  auth: Session,
  value: string,
  remove: boolean,
) {
  const { data } = await (remove
    ? request("watchlist/" + value, { method: "DELETE", auth })
    : request("watchlist", {
        method: "POST",
        auth,
        body: { fund_code: value },
      }));
  if (remove) z.object({ deleted: z.boolean() }).parse(data);
  else
    z.object({ fund_code: z.literal(value), added: z.boolean() }).parse(data);
}
export function localCodes() {
  try {
    return [
      ...new Set(
        code
          .array()
          .parse(JSON.parse(localStorage.getItem("lof_favorites") ?? "[]")),
      ),
    ];
  } catch {
    return null;
  }
}

const formats = [0, 1, 2, 3, 4].map(
  (d) =>
    new Intl.NumberFormat("zh-CN", {
      minimumFractionDigits: d,
      maximumFractionDigits: d,
      useGrouping: false,
    }),
);
export function decimal(n: number | null | undefined, d: 0 | 2 | 3 | 4 = 2) {
  if (n == null || !Number.isFinite(n)) return "—";
  const formatted = formats[d]!.format(n);
  return Number(formatted) === 0 ? formats[d]!.format(0) : formatted;
}
export function money(n?: number | null) {
  if (n == null || !Number.isFinite(n)) return "—";
  const amount = Math.abs(n);
  if (Number(decimal(amount / 1e4)) >= 1e4) return decimal(n / 1e8) + "亿元";
  if (Number(decimal(amount)) >= 1e4) return decimal(n / 1e4) + "万元";
  return decimal(n) + "元";
}
export function pct(n?: number | null) {
  const value = decimal(n);
  return value === "—" ? value : (Number(value) > 0 ? "+" : "") + value + "%";
}
export function tone(n?: number | null) {
  const value = Number(decimal(n));
  return value > 0 ? "up" : value < 0 ? "down" : "";
}
export const cross = (f: Fund) =>
  f.fund_type === "QDII" || f.fund_type === "指数型-海外股票";
export function time(value?: string | null) {
  if (!value) return "时点未知";
  if (!/(Z|[+-]\d\d:\d\d)$/.test(value) || !Number.isFinite(Date.parse(value)))
    return value.replace("T", " ");
  return new Date(value).toLocaleString("zh-CN", {
    timeZone: "Asia/Shanghai",
    hour12: false,
  });
}

type Page = Awaited<ReturnType<typeof fetchPage>>;
type Flight = {
  controller: AbortController;
  result: Promise<Page>;
  readers: number;
};
const pending = new Map<string, Flight>();
const recent = new Map<string, { page: Page; expires: number }>();

export function invalidatePages() {
  clearPublic?.();
  recent.clear();
  for (const f of pending.values()) f.controller.abort();
  pending.clear();
}

// Only anonymous board GETs share a flight. Searches and private subsets
// remain bound to the caller and never enter the page cache.
export async function list(
  query: string,
  signal: AbortSignal,
  subset?: string[],
) {
  signal.throwIfAborted();
  if (publicMarket) {
    const legacy = await import("./public-market");
    signal.throwIfAborted();
    clearPublic = legacy.invalidate;
    return legacy.listPublic(query, signal, subset);
  }
  const params = new URLSearchParams(query);
  if (
    subset ||
    params.has("search") ||
    !["lof", "etf"].includes(params.get("filter_mode") ?? "")
  )
    return fetchPage(query, signal, subset);
  const now = Date.now();
  for (const [key, item] of recent) if (item.expires <= now) recent.delete(key);
  const cached = recent.get(query);
  if (cached && navigator.onLine) return cached.page;
  let flight = pending.get(query);
  if (!flight) {
    const controller = new AbortController();
    const result = fetchPage(query, controller.signal)
      .then((page) => {
        controller.signal.throwIfAborted();
        if (
          navigator.onLine &&
          page.rows.length &&
          page.rows.length <= Number(params.get("size"))
        ) {
          for (const [key, entry] of recent) {
            if (
              entry.page.meta.latest_trading_date !==
                page.meta.latest_trading_date ||
              entry.page.meta.data_timestamp !== page.meta.data_timestamp
            )
              recent.delete(key);
          }
          const first = recent.keys().next();
          if (recent.size >= 6 && !first.done) recent.delete(first.value);
          recent.set(query, { page, expires: Date.now() + 12000 });
        }
        return page;
      })
      .finally(() => {
        if (pending.get(query)?.controller === controller)
          pending.delete(query);
      });
    flight = { controller, result, readers: 0 };
    pending.set(query, flight);
  }
  const shared = flight;
  shared.readers++;
  let released = false;
  function release() {
    if (released) return;
    released = true;
    signal.removeEventListener("abort", release);
    if (--shared.readers === 0)
      queueMicrotask(() => {
        if (!shared.readers && pending.get(query) === shared) {
          pending.delete(query);
          shared.controller.abort();
        }
      });
  }
  signal.addEventListener("abort", release, { once: true });
  try {
    const value = await shared.result;
    signal.throwIfAborted();
    return value;
  } finally {
    release();
  }
}
