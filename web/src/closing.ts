import { z } from "zod";
import type { Fund, list } from "./api";

const MAX = 8 * 1024 * 1024,
  DAY = 86400000;
const path = "/snapshots/closing.json";
const cacheName = "jkc-public-closing-v1";
const date = z.iso.date(),
  timestamp = z.iso.datetime();
const number = z.number().nullable(),
  positive = z.number().positive().nullable(),
  flag = z.boolean().nullable();
const text = new TextEncoder();
const row = z.strictObject({
  code: z.string().regex(/^\d{6}$/),
  name: z
    .string()
    .refine((s) => !!s.trim() && [...s].length <= 100 && !/\p{Cc}/u.test(s)),
  market: z.string().refine((s) => text.encode(s).length <= 12),
  fund_type: z
    .string()
    .refine((s) => text.encode(s).length <= 100)
    .nullable(),
  trade_date: date.nullable(),
  nav_date: date.nullable(),
  price: positive,
  nav: positive,
  premium_rate: number,
  avg_premium_3d: number,
  amount: z.number().nonnegative().nullable(),
  volume: z.number().int().nonnegative().nullable(),
  change_pct: number,
  turnover_rate: number,
  is_suspended: flag,
  can_purchase: flag,
  state: z.enum(["current", "missing", "stale"]),
});
const board = z.array(row).min(1).max(10000);
const artifact = z.strictObject({
  version: z.literal("jkc-closing-v1"),
  source: z.literal("local_closing"),
  generated_at: timestamp,
  expected_close: date,
  expires_at: timestamp,
  lof: board,
  etf: board,
});
type Artifact = z.infer<typeof artifact>;
export type Result = Awaited<ReturnType<typeof list>> & {
  closing?: { date: string; expires: number; excluded: number };
};
export class ClosingError extends Error {}
function reject(reason = "收盘快照校验失败，已停止展示"): never {
  throw new ClosingError(reason);
}

// Rust format!("{:.4}") rounds binary ties to even. Exact half-way values
// for four decimals occur only at odd multiples of 1/32.
export function premium(price: number | null, nav: number | null) {
  if (price == null || nav == null) return null;
  const raw = ((price - nav) / nav) * 100;
  if (!Number.isFinite(raw)) reject();
  const odd = raw * 32;
  if (Number.isSafeInteger(odd) && Math.abs(odd % 2) === 1) {
    const scaled = Math.trunc(raw * 1e4);
    return (scaled + Math.sign(raw) * Math.abs(scaled % 2)) / 1e4;
  }
  return Number(raw.toFixed(4));
}
function validated(value: unknown, now: number) {
  const a = artifact.safeParse(value);
  if (!a.success) reject();
  const file = a.data,
    expected = file.expected_close,
    generated = Date.parse(file.generated_at);
  const close = Date.parse(expected + "T15:00:00+08:00"),
    expires = Date.parse(file.expires_at);
  if (
    expected < "1990-01-01" ||
    generated > now ||
    generated < close ||
    expires !== close + 4 * DAY
  )
    reject();
  if (now >= expires) reject("收盘快照已过期，请重试在线行情");
  const known = new Map<string, string>();
  for (const rows of [file.lof, file.etf]) {
    let last = "",
      valid = 0;
    for (const r of rows) {
      const d = r.trade_date,
        n = r.nav_date;
      if (r.code <= last || (d && d > expected) || (n && (!d || n > d)))
        reject();
      last = r.code;
      const state =
        !d || !n || r.price == null || r.nav == null
          ? "missing"
          : d !== expected || Date.parse(expected) - Date.parse(n) > 14 * DAY
            ? "stale"
            : "current";
      if (state !== r.state || premium(r.price, r.nav) !== r.premium_rate)
        reject();
      if (state === "current") valid++;
      const json = JSON.stringify(r);
      if (known.has(r.code) && known.get(r.code) !== json) reject();
      known.set(r.code, json);
    }
    if (!valid) reject("收盘快照缺少有效板块，已停止展示");
  }
  return file;
}
async function bounded(response: Response) {
  const body = response.body;
  if (
    response.status !== 200 ||
    !body ||
    response.headers
      .get("content-type")
      ?.split(";")[0]
      ?.trim()
      .toLowerCase() !== "application/json" ||
    Number(response.headers.get("content-length")) > MAX
  )
    reject();
  const reader = body.getReader(),
    parts: Uint8Array[] = [];
  let size = 0;
  for (;;) {
    const chunk = await reader.read();
    if (chunk.done) break;
    size += chunk.value.byteLength;
    if (size > MAX) {
      await reader.cancel();
      reject();
    }
    parts.push(chunk.value);
  }
  const bytes = new Uint8Array(size);
  let i = 0;
  for (const part of parts) {
    bytes.set(part, i);
    i += part.length;
  }
  return bytes;
}
export async function verify(
  response: Response,
  pin: string,
  now = Date.now(),
) {
  try {
    const bytes = await bounded(response);
    const hash = await crypto.subtle.digest("SHA-256", bytes);
    if (
      Array.from(new Uint8Array(hash), (x) =>
        x.toString(16).padStart(2, "0"),
      ).join("") !== pin
    )
      reject();
    const decoded = new TextDecoder("utf-8", { fatal: true }).decode(bytes);
    const file = validated(JSON.parse(decoded), now);
    return { file, bytes };
  } catch (e) {
    if (e instanceof ClosingError) throw e;
    return reject();
  }
}
async function download(pin: string, signal: AbortSignal) {
  let response: Response;
  try {
    response = await fetch(path, {
      mode: "same-origin",
      redirect: "error",
      credentials: "omit",
      cache: "no-store",
      referrerPolicy: "no-referrer",
      signal: AbortSignal.any([signal, AbortSignal.timeout(8000)]),
    });
  } catch {
    signal.throwIfAborted();
    const local = await globalThis.caches
      ?.open(cacheName)
      .then((c) => c.match(path))
      .catch(() => undefined);
    if (!local) reject("当前没有可用的收盘快照");
    return (await verify(local, pin)).file;
  }
  const { file, bytes } = await verify(response, pin);
  signal.throwIfAborted();
  // Store only the verified public bytes. Never persist query parameters,
  // caller-specific filters, API envelopes, cookies or upstream headers.
  if (!/no-store|private/i.test(response.headers.get("cache-control") ?? ""))
    await globalThis.caches
      ?.open(cacheName)
      .then((cache) =>
        cache.put(
          path,
          new Response(bytes, {
            headers: { "Content-Type": "application/json" },
          }),
        ),
      )
      .catch(() => {});
  return file;
}
const numeric = [
  "amount",
  "nav",
  "premium_rate",
  "turnover_rate",
  "change_pct",
  "volume",
  "price",
] as const;
export function page(file: Artifact, query: string, subset?: string[]): Result {
  const p = new URLSearchParams(query),
    mode = p.get("filter_mode");
  const expires = Date.parse(file.expires_at);
  if (Date.now() >= expires) reject("收盘快照已过期，请重试在线行情");
  let rows: Artifact["lof"];
  if (mode === "lof" || mode === "etf") rows = file[mode];
  else if (mode === null && subset?.length) {
    const codes = new Set(subset);
    rows = [
      ...new Map(
        [...file.lof, ...file.etf]
          .filter((r) => codes.has(r.code))
          .map((r) => [r.code, r]),
      ).values(),
    ];
  } else reject();
  const search = p.get("search")?.trim().toLowerCase(),
    type = p.get("fund_type");
  const included = (x: number | null, k: string, lower = true) =>
    !p.has(k) ||
    (x != null && (lower ? x >= Number(p.get(k)) : x <= Number(p.get(k))));
  const filtered = rows.filter(
    (r) =>
      r.state === "current" &&
      (!search ||
        r.name.toLowerCase().includes(search) ||
        r.code.includes(search)) &&
      (!type || type === r.fund_type) &&
      (p.get("show_suspended") === "true" || !r.is_suspended) &&
      (p.get("show_unpurchasable") === "true" || r.can_purchase !== false) &&
      included(r.amount, "amount_min") &&
      included(r.amount, "amount_max", false) &&
      included(r.premium_rate, "premium_min") &&
      included(r.premium_rate, "premium_max", false) &&
      included(r.turnover_rate, "turnover_min"),
  );
  const sort = p.get("sort") ?? "premium_rate";
  const key =
    sort === "aum"
      ? "premium_rate"
      : sort === "close"
        ? "price"
        : sort === "est_nav"
          ? "nav"
          : sort === "est_premium_rate"
            ? "premium_rate"
            : sort;
  const direction = p.get("order") === "asc" ? 1 : -1;
  const col = numeric.find((n) => n === key);
  filtered.sort((a, b) => {
    const x = col ? a[col] : key === "name" ? a.name : a.code,
      y = col ? b[col] : key === "name" ? b.name : b.code;
    if (x == null && y != null) return 1;
    if (y == null && x != null) return -1;
    if (x != null && y != null && x !== y) return (x < y ? -1 : 1) * direction;
    return a.code.localeCompare(b.code);
  });
  const rates = filtered.map((r) => r.premium_rate!);
  const size = Number(p.get("size") || 50),
    offset = (Number(p.get("page") || 1) - 1) * size;
  const funds: Fund[] = filtered.slice(offset, offset + size);
  return {
    rows: funds,
    query,
    at: "",
    closing: {
      date: file.expected_close,
      expires,
      excluded: rows.filter((r) => r.state !== "current").length,
    },
    meta: {
      data_type: "closing",
      latest_trading_date: file.expected_close,
      total: filtered.length,
      realtime_available: false,
      kpi: {
        premium_count: rates.filter((r) => r > 0).length,
        discount_count: rates.filter((r) => r < 0).length,
        flat_count: rates.filter((r) => r === 0).length,
        avg_premium_rate: rates.length
          ? rates.reduce((a, b) => a + b, 0) / rates.length
          : null,
      },
    },
  };
}
export async function fallback(
  query: string,
  pin: string,
  signal: AbortSignal,
  subset?: string[],
) {
  return page(await download(pin, signal), query, subset);
}
