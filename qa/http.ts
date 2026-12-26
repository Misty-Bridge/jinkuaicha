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
    check(meta.total === 106 && meta.total_pages === 2, "page count");
    check(
      meta.kpi?.premium_count === 1 &&
        meta.kpi.discount_count === 1 &&
        meta.kpi.valid_count === 106 &&
        meta.kpi.flat_count === 104 &&
        meta.kpi.total_amount === 1060000,
      "global KPI",
    );
    rows.push(...data.map((x) => x.code));
  }
  const expected = [1, ...Array.from({ length: 104 }, (_, i) => i + 4), 3].map(
    (n) => String(n).padStart(6, "0"),
  );
  check(
    JSON.stringify(rows) === JSON.stringify(expected),
    "global order or duplicate",
  );
  check(
    (await api("funds?search=000107")).data[0]?.code === "000107",
    "search",
  );
  check((await api("funds?filter_mode=lof")).meta.total === 105, "LOF");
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
    series[0].est_nav === null && series[0].est_nav_time === null,
    "unverified slice",
  );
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
    for (const mode of ["identity", "market"]) {
      await group("restricted database " + mode, () =>
        restricted(db, url, mode),
      );
      await group("isolated " + mode, () =>
        server(
          null,
          false,
          async ({ api, direct }) => {
            const health = (await api("health")).data;
            check(
              health.service === mode && health.status === "degraded",
              "service mode",
            );
            check((await direct("/readyz")).status === 503, "no DB readiness");
            await api(mode === "market" ? "auth/me" : "funds", 404);
            await api(mode === "market" ? "funds" : "auth/me", 503);
          },
          mode,
        ),
      );
    }
    await server(url, false, async (s) => {
      await group("registration disabled", () =>
        s.api("auth/register", 403, "POST", account(0)),
      );
      await group("recovery queue disabled", () =>
        s.api("auth/recover", 503, "POST", { email: account(4).email }),
      );
      await group("CORS", () => cors(s));
      await group("pagination KPI", () => market(s));
      await group("NAV", () => nav(s));
      await group("supplemental routes", () => expanded(s));
      await group("daily and SSE", () => daily(s));
      await group("selection and visibility", () => selection(s, db));
      await group("fees and dated holdings", () => fees(s, db));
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
    await server(
      url,
      true,
      async (s) => {
        await group("identity via Pages + direct", () => identity(s, db));
        await group("password rotation", () => password(s, db));
        await group("role, ban, unban, closure", () => management(s, db));
        if (process.argv.includes("--modules"))
          await group("formulas and alerts", () => modules(s, db));
      },
      "combined",
      true,
    );
  }),
);
process.exitCode = failed ? 1 : 0;

async function password({ api }, db) {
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
  check(
    (
      await db.query(
        "select count(*)::int as n from jkc_identity.recovery where account_id=$1",
        [a.user.id],
      )
    ).rows[0].n === 1,
    "local queue",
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
async function selection({ api }, db) {
  const codes = Array.from({ length: 107 }, (_, i) =>
    String(107 - i).padStart(6, "0"),
  );
  const list = async (params = {}) =>
    api(
      "funds/query",
      200,
      "POST",
      { codes, sort: "code", order: "asc", ...params },
      undefined,
      true,
    );
  check(
    (await list({ page: 2, size: 100 })).data[5]?.code === "000107",
    "global page",
  );
  check(
    (await list({ search: "000107" })).meta.total === 1,
    "search beyond first 100",
  );
  check(
    (await list({ order: "desc", size: 1 })).data[0].code === "000107",
    "selection order",
  );
  const all = await list({
    codes: [...codes, "000001"],
    show_missing_premium: true,
  });
  check(
    all.meta.total === 107 && all.meta.kpi.valid_count === 106,
    "dedup and missing",
  );
  await api("funds/query", 422, "POST", { codes: [] });
  await api("funds/query", 422, "POST", { codes: Array(5001).fill("000001") });
  try {
    await db.query(
      "update fund_daily set suspension_status='suspended' where code='000004';insert into fund_fee(code,purchase_status) values('000005','suspended');refresh materialized view fund_snapshot",
    );
    check((await list()).meta.total === 104, "default selection");
    check((await api("funds")).meta.total === 104, "default list");
    for (const key of [
      "show_missing_premium",
      "show_suspended",
      "show_unpurchasable",
    ]) {
      check((await list({ [key]: true })).meta.total === 105, "POST " + key);
      check(
        (await api("funds?" + key + "=true")).meta.total === 105,
        "GET " + key,
      );
    }
    check(
      (await api("funds/batch?codes=000002,000004,000005")).data.length === 3,
      "detail visibility exemption",
    );
  } finally {
    await db.query(
      "update fund_daily set suspension_status=null where code='000004';delete from fund_fee where code='000005';refresh materialized view fund_snapshot",
    );
  }
}

async function fees({ api }, db) {
  for (const code of ["000001", "000003"]) {
    const calc = async () => (await api("funds/" + code + "/profit")).data;
    const missing = await calc();
    check(
      missing.available === false &&
        missing.reason ===
          (code === "000001" ? "缺少有效申购费率" : "缺少有效赎回费率"),
      "directional fee",
    );
    await db.query(
      "insert into fund_fee(code,purchase_fee_rate,redemption_fee_rate) values($1,0,0)",
      [code],
    );
    check((await calc()).available === true, "zero fee");
  }
  try {
    await db.query(
      "update fund_holdings set report_date=null where code='000001'",
    );
    const history = (await api("funds/000001/chart?days=2")).data.at(-1);
    check(
      history.est_nav === null &&
        history.est_nav_time === null &&
        history.nav === 1,
      "undated holdings",
    );
    check(
      (await api("funds/000001/holdings")).data.holdings.length === 1,
      "preserve undated holdings",
    );
  } finally {
    await db.query(
      "update fund_holdings set report_date='2025-12-31' where code='000001'",
    );
  }
}
async function restricted(admin, url, mode) {
  const { Client } = await import("pg");
  const identity = mode === "identity";
  const name = identity ? "jkc_identity" : "qa_market";
  await admin.query("CREATE ROLE " + name + " LOGIN");
  await admin.query(
    "CREATE DATABASE " + name + " ENCODING 'UTF8' TEMPLATE template0",
  );
  const setup = url.replace("/qa?", "/" + name + "?");
  const endpoint = new URL(setup);
  endpoint.username = name;
  const db = new Client({
    connectionString: setup,
    connectionTimeoutMillis: 4000,
  });
  await db.connect();
  try {
    await db.query("REVOKE CREATE ON SCHEMA public FROM PUBLIC");
    if (identity) {
      await db.query(read("../crates/identity/migrations/0001_identity.sql"));
      await db.query(`
        GRANT USAGE ON SCHEMA jkc_identity TO jkc_identity;
        GRANT SELECT(id,email,nickname,password_hash,state,role,avatar_id), UPDATE(password_hash,last_login) ON jkc_identity.accounts TO jkc_identity;
        GRANT SELECT,INSERT,DELETE ON jkc_identity.sessions TO jkc_identity;
        GRANT SELECT,INSERT(fund_code,account_id),DELETE ON jkc_identity.watchlist TO jkc_identity;
        GRANT SELECT,INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO jkc_identity;
      `);
    } else {
      await db.query(read("../crates/market/schema.sql"));
      await db.query(
        "GRANT SELECT ON fund_snapshot,fund_info,fund_daily,fund_fee,fund_holdings,fund_category,asset_master,asset_daily,fund_asset_map,trade_calendar,fund_est_verified TO qa_market",
      );
    }
    const input = account(90);
    await server(
      endpoint.href,
      false,
      async ({ api, direct }) => {
        check((await direct("/readyz")).status === 503, "empty database");
        if (identity) {
          await server(setup, true, async (s) => {
            const a = (await s.api("auth/register", 200, "POST", input)).data;
            await s.api("auth/logout", 200, "POST", undefined, a);
          });
        } else await db.query(read("seed.sql"));
        check((await direct("/readyz")).ok, "seeded database");
        if (identity) {
          await api("funds",404);
          const caps=(await api("auth/capabilities")).data;
          check(caps.mode==="identity"&&["registration","recovery","management","rules","avatars"].every(k=>caps[k]===false),"identity capabilities");
          await api("auth/register", 404, "POST", account(91));
          const a = (await api("auth/login", 200, "POST", input)).data;
          await api("auth/me", 200, "GET", undefined, a);
          await api("watchlist", 200, "POST", { fund_code: "000001" }, a);
          check(
            (await api("watchlist", 200, "GET", undefined, a)).data.length ===
              1,
            "limited watchlist",
          );
          await api("watchlist/000001", 200, "DELETE", undefined, a);
          const prefs = (await api("settings", 200, "GET", undefined, a)).data;
          await api("settings", 200, "PUT", { ...prefs, dark_mode: "dark" }, a);
          check(
            (await api("settings", 200, "GET", undefined, a)).data.dark_mode ===
              "dark",
            "limited settings",
          );
          await api("auth/logout", 200, "POST", undefined, a);
          await api("auth/me", 401, "GET", undefined, a);
        } else {
          await api("auth/me", 404);
          await api("auth/capabilities",404);
          await market({ api });
        }
      },
      mode,
    );
  } finally {
    await db.end();
  }
}
