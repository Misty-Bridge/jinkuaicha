import { randomUUID } from "node:crypto";
import { check, database, origin, server, read } from "./local.ts";

let failed = 0;
async function group(name, fn) {
  try {
    await fn();
    console.log("PASS", name);
  } catch (e) {
    failed++;
    // No response dumps, SQL, request headers, session details or environment.
    console.log(
      "FAIL",
      name,
      e.name === "QaFailure" ? e.message : e.code || e.name,
    );
  }
}
const account = (n) => ({
  email: "sample" + n + "@example.invalid",
  password: randomUUID(),
});
async function cors({ direct }) {
  for (const method of ["GET", "POST", "PUT", "PATCH", "DELETE"]) {
    const r = await direct("/api/v1/settings", {
      method: "OPTIONS",
      headers: {
        Origin: origin,
        "Access-Control-Request-Method": method,
        "Access-Control-Request-Headers": "authorization,content-type",
      },
    });
    const h = (k) => r.headers.get(k)?.toLowerCase() ?? "";
    check(
      r.ok && h("access-control-allow-origin") === origin,
      "origin " + method,
    );
    check(
      h("access-control-allow-methods").includes(method.toLowerCase()),
      "method " + method,
    );
    check(
      ["authorization", "content-type"].every((k) =>
        h("access-control-allow-headers").includes(k),
      ),
      "headers",
    );
    check(
      h("vary").includes("origin") && h("cache-control").includes("no-store"),
      "preflight caching",
    );
  }
  for (const o of [origin, "https://other.invalid"]) {
    const r = await direct("/api/v1/health", { headers: { Origin: o } });
    check(
      r.headers.get("access-control-allow-origin") ===
        (o === origin ? o : null),
      "CORS actual",
    );
  }
}
async function identity({ api }, db) {
  await api("watchlist", 401);
  const input = account(1);
  const a = (await api("auth/register", 200, "POST", input)).data;
  const b = (await api("auth/register", 200, "POST", account(2))).data;
  check(
    a.user.id !== b.user.id && Date.parse(a.expires_at) > Date.now(),
    "session",
  );
  check(
    (await api("auth/me", 200, "GET", undefined, a, true)).data.id ===
      a.user.id,
    "proxy me",
  );
  const prefs = {
    page_size: 50,
    dark_mode: "dark",
    default_page: "etf",
    show_suspended: false,
    columns_config: { order: ["nav", "code"] },
  };
  await api("settings", 200, "PUT", prefs, a, true);
  const f = { fund_code: "000001" };
  for (const first of [true, false])
    check(
      (await api("watchlist", 200, "POST", f, a, true)).data.added === first,
      "duplicate",
    );
  check(
    !(await api("watchlist", 200, "GET", undefined, b)).data.length,
    "B isolation",
  );
  check(
    (await api("settings", 200, "GET", undefined, b)).data.dark_mode ===
      "light",
    "B settings",
  );
  await api("auth/logout", 200, "POST", undefined, a, true);
  await api("auth/me", 401, "GET", undefined, a);
  const next = (await api("auth/login", 200, "POST", input)).data;
  check(
    (await api("watchlist", 200, "GET", undefined, next)).data[0]?.fund_code ===
      f.fund_code,
    "relogin",
  );
  const saved = (await api("settings", 200, "GET", undefined, next)).data;
  check(
    Object.keys(prefs).every(
      (k) => JSON.stringify(saved[k]) === JSON.stringify(prefs[k]),
    ),
    "prefs",
  );
  check(
    (await api("watchlist/000001", 200, "DELETE", undefined, next, true)).data
      .deleted,
    "proxy delete",
  );
  await db.query(
    "update jkc_identity.accounts set state='banned' where id=$1",
    [next.user.id],
  );
  await api("auth/me", 401, "GET", undefined, next);
  await api("watchlist", 401, "GET", undefined, next);
  await db.query(
    "update jkc_identity.sessions set expires_at=now()-interval '1 second' where account_id=$1",
    [b.user.id],
  );
  await api("auth/me", 401, "GET", undefined, b);
}
async function market({ api }) {
  const first = await api("funds");
  check(first.meta.size === 50 && first.data.length === 50, "default size");
  for (const path of [
    "funds?size=101",
    "funds?page=0",
    "funds/000001/chart?days=366",
  ])
    await api(path, 422);
  const rows = [];
  for (let page = 1; page <= 2; page++) {
    const { meta, data } = await api(
      "funds?order=desc&sort=amount&size=100&page=" + page,
    );
    check(meta.total === 107 && meta.total_pages === 2, "page count");
    check(
      meta.kpi?.premium_count === 1 &&
        meta.kpi.discount_count === 1 &&
        meta.kpi.valid_count === 106 &&
        meta.kpi.flat_count === 104 &&
        meta.kpi.total_amount === 1071000,
      "global KPI",
    );
    rows.push(...data.map((x) => x.code));
  }
  const expected = [
    1,
    2,
    ...Array.from({ length: 104 }, (_, i) => i + 4),
    3,
  ].map((n) => String(n).padStart(6, "0"));
  check(
    JSON.stringify(rows) === JSON.stringify(expected),
    "global order or duplicate",
  );
  check(
    (await api("funds?search=000107")).data[0]?.code === "000107",
    "search",
  );
  check((await api("funds?filter_mode=lof")).meta.total === 106, "LOF");
  check((await api("funds?filter_mode=etf")).meta.total === 2, "ETF");
}
async function nav({ api }) {
  const d = (await api("funds/000001")).data;
  check(
    d.price === 1.1 &&
      d.nav === 1 &&
      d.premium_rate === 10 &&
      d.avg_premium_3d === 4,
    "confirmed NAV",
  );
  check((await api("funds/000002")).data.premium_rate === null, "missing NAV");
  const series = (await api("funds/000001/chart?days=2")).data;
  const last = series.at(-1);
  check(series.length === 2 && series[0].date < last.date, "chart order");
  check(
    last.est_nav === 1.05 &&
      Date.parse(last.est_nav_time) === Date.parse("2026-01-05T07:10Z"),
    "15:10 cutoff",
  );
  check(
    last.est_nav_realized === null && last.est_nav_error === null,
    "different NAV date",
  );
}

await group("degraded", () =>
  server(null, false, async ({ api, direct }) => {
    check(
      (await direct("/healthz")).ok && (await direct("/readyz")).status === 503,
      "readiness",
    );
    check((await api("health")).data.status === "degraded", "health");
    await api("funds", 503);
    await api("auth/me", 503);
  }),
);
await group("database lifecycle", () =>
  database(async (db, url) => {
    await server(url, false, async (s) => {
      await group("registration disabled", () =>
        s.api("auth/register", 403, "POST", account(0)),
      );
      await group("CORS", () => cors(s));
      await group("pagination KPI", () => market(s));
      await group("NAV", () => nav(s));
      await group("supplemental routes", () => expanded(s));
      await group("daily and SSE", () => daily(s));
      await group("data timestamp", async () => {
        const before = Date.now() - 1500;
        const meta = (await s.api("funds")).meta;
        check(meta.latest_trading_date === "2026-01-05", "trade date");
        check(
          Date.parse(meta.data_timestamp) >= before &&
            Date.parse(meta.data_timestamp) <= Date.now() + 1500,
          "response timestamp",
        );
        const row = (await s.api("funds/000001")).data;
        check(
          row.trade_date === "2026-01-05" && row.nav_date === "2026-01-02",
          "distinct dates",
        );
      });
    });
    await server(url, true, async (s) => {
      await group("identity via Pages + direct", () => identity(s, db));
      await group("password rotation", () => password(s));
      await group("role, ban, unban, closure", () => management(s, db));
      if (process.argv.includes("--modules"))
        await group("formulas and alerts", () => modules(s, db));
    });
  }),
);
process.exitCode = failed ? 1 : 0;

async function password({ api }) {
  const input = account(4);
  const a = (await api("auth/register", 200, "POST", input)).data;
  const b = (await api("auth/login", 200, "POST", input)).data;
  await api("auth/me", 200, "PUT", { nickname: "合成昵称" }, a);
  check(
    (await api("auth/me", 200, "GET", undefined, b)).data.nickname ===
      "合成昵称",
    "nickname",
  );
  const password = randomUUID();
  await api(
    "auth/password",
    200,
    "POST",
    { current_password: input.password, password },
    a,
  );
  for (const session of [a, b])
    await api("auth/me", 401, "GET", undefined, session);
  const c = (await api("auth/login", 200, "POST", { ...input, password })).data;
  check(c.user.id === a.user.id, "password update");
  check(
    (await api("auth/recover", 200, "POST", { email: input.email })).data
      .accepted,
    "recovery request",
  );
}
async function expanded({ api }) {
  const batch = (await api("funds/batch?codes=000001,000003")).data;
  check(
    batch.length === 2 && batch.some((f) => f.premium_rate === -10),
    "batch discount",
  );
  check((await api("funds/rankings")).data[0].code === "000001", "rankings");
  check(
    (await api("funds/000001/holdings")).data.holdings[0].weight === 40,
    "holding weight",
  );
  check((await api("funds/000001/est_nav")).data === null, "stale slice");
  check(
    (await api("funds/000001/profit")).data.code === "000001",
    "profit envelope",
  );
  check((await api("assets")).meta.total === 1, "assets");
  check((await api("assets/699991")).data.name === "成分样本", "asset detail");
  check(
    (await api("assets/699991/funds")).data[0].fund_code === "000001",
    "asset link",
  );
}
async function management({ api }, db) {
  const operator = account(5),
    person = account(6);
  const register = async (body) =>
    (await api("auth/register", 200, "POST", body)).data;
  const admin = await register(operator),
    user = await register(person);
  await api("admin/users", 403, "GET", undefined, user);
  await db.query("update jkc_identity.accounts set role='admin' where id=$1", [
    admin.user.id,
  ]);
  await api("admin/users", 200, "GET", undefined, admin);
  for (const action of ["ban", "unban"]) {
    const changed = (
      await api(
        "admin/users/" + user.user.id,
        200,
        "POST",
        { action, current_password: operator.password },
        admin,
      )
    ).data;
    check(
      changed.state === (action === "ban" ? "banned" : "active"),
      "status transition",
    );
    await api("auth/me", 401, "GET", undefined, user);
  }
  const restored = (await api("auth/login", 200, "POST", person)).data;
  const close = (
    await api(
      "auth/close",
      200,
      "POST",
      { confirm: true, current_password: person.password },
      restored,
    )
  ).data;
  check(close.closed && close.cleanup_pending, "closure pending");
  await api("auth/me", 401, "GET", undefined, restored);
}
async function modules({ api }, db) {
  await db.query(read("../crates/formula/schema.sql"));
  await db.query(read("../crates/operations/schema.sql"));
  const a = (await api("auth/register", 200, "POST", account(7))).data;
  const b = (await api("auth/register", 200, "POST", account(8))).data;
  const send = async (path, method = "GET", body?, status = 200, session = a) =>
    (await api(path, status, method, body, session, true)).data;
  const g = await send("formulas/groups", "POST", { name: "合成测试" });
  const f = await send("formulas", "POST", {
    name: "sample",
    expression: "close/nav-1",
    group_id: g.id,
  });
  const path = "formulas/" + f.id;
  check((await send(path)).version === 1, "initial formula version");
  await send(path + "?version=1", "PUT", { expression: "close" });
  await send(path + "?version=1", "PUT", { expression: "nav" }, 409);
  check((await send(path)).version === 2, "stale write");
  check(
    !(await send("formulas", "GET", undefined, 200, b)).length,
    "B formula isolation",
  );
  await send(path, "DELETE");
  await send("formulas/groups/" + g.id, "DELETE");
  const alert = await send("alerts", "POST", {
    name: "样例",
    fund_code: "000001",
    condition: {
      op: "and",
      conditions: [
        { field: "premium_rate", op: ">", value: 5 },
        { field: "price", op: "<=", value: 1.1 },
      ],
    },
  });
  check(
    !(await send("alerts", "GET", undefined, 200, b)).length,
    "B alert isolation",
  );
  await send("alerts/" + alert.id + "/toggle", "PUT", { is_active: false });
  check((await send("alerts"))[0].is_active === false, "toggle");
  await send("alerts/" + alert.id, "DELETE");
  check(!(await send("alerts")).length, "alert deletion");
}
async function daily({ api, direct }) {
  const range = "from_date=2025-12-30&to_date=2026-01-05";
  const single = await api(
    "data/fund/000001?" + range + "&fields=close,nav&limit=2&page=2",
    200,
    "GET",
    undefined,
    undefined,
    true,
  );
  check(
    single.meta.total === 4 &&
      single.meta.total_pages === 2 &&
      single.data[0].nav === null &&
      single.data[1].close === 1.1,
    "history window",
  );
  const batch = await api("data/batch?codes=000001,000003&" + range);
  check(
    batch.data.length === 5 && batch.data[4].code === "000003",
    "history batch",
  );
  const asset = await api("data/asset/699991?" + range + "&fields=close");
  check(asset.data[0].close === 12.34, "underlying");
  const events = await direct("/api/v1/stream");
  check(
    events.ok &&
      events.headers.get("content-type")?.includes("text/event-stream"),
    "SSE mime",
  );
  const reader = events.body.getReader();
  let text = "";
  try {
    while (!text.includes("\n\n") && text.length < 4096) {
      const { done, value } = await reader.read();
      if (done) break;
      text += new TextDecoder().decode(value);
    }
    check(
      text.includes("event: ready") && text.includes("retry: 5000"),
      "SSE ready",
    );
  } finally {
    await reader.cancel();
  }
}
