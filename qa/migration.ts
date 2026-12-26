import { randomUUID } from "node:crypto";
import { execFileSync } from "node:child_process";
import { check, database, read, server } from "./local.ts";

let step = "startup";
async function migration(db, url) {
  const { Client } = await import("pg");
  await db.query("CREATE DATABASE legacy ENCODING 'UTF8' TEMPLATE template0");
  const src = new Client({ connectionString: url.replace("/qa?", "/legacy?") });
  const { port, username } = new URL(url);
  const transfer = (mode) => {
    step = mode;
    execFileSync("target/debug/qa-transfer.exe", [port, username, mode], {
      stdio: "ignore",
      windowsHide: true,
      timeout: 30000,
      env: { SystemRoot: process.env.SystemRoot },
    });
  };
  await src.connect();
  try {
    step = "schema";
    await src.query(read("source.sql"));
    const users = [];
    for (let i = 0; i < 29; i++) {
      const id = randomUUID(),
        email = "legacy" + i + "@example.invalid",
        password = randomUUID().slice(0, 9);
      users.push({ id, email, password });
      await src.query(
        `INSERT INTO auth.users VALUES($1,$2,CASE WHEN $3 THEN now() END,
        crypt($4,gen_salt('bf',4)),CASE WHEN $5 THEN now()+interval '1 day' END,now(),null,null)`,
        [id, email, i < 23, password, i === 22],
      );
      await src.query(
        "INSERT INTO profiles VALUES($1,$2,$3,$4,'active',null)",
        [id, email, "样本" + i, i === 0 ? "admin" : "user"],
      );
      if (i < 8)
        await src.query(
          `INSERT INTO fund_favorites SELECT $1,lpad(($2::int+n)::text,6,'0'),now()
        FROM generate_series(1,$3::int)n`,
          [id, i * 100, i === 0 ? 13 : 12],
        );
    }
    const links = async (c, table, key) =>
      (
        await c.query(
          "SELECT " +
            key +
            "::text AS owner,fund_code FROM " +
            table +
            " ORDER BY 1,2",
        )
      ).rows;
    const original = JSON.stringify(
      await links(src, "fund_favorites", "user_id"),
    );
    const target = async () =>
      JSON.stringify(await links(db, "jkc_identity.watchlist", "account_id"));
    transfer("dry");
    check(
      (await db.query("select 1 from jkc_identity.accounts")).rowCount === 0,
      "dry run rollback",
    );
    transfer("apply");
    check((await target()) === original, "ownership");
    const summary = (
      await db.query(`select count(*)::int n,count(*) filter(where confirmed)::int confirmed,
      count(*) filter(where state='pending')::int pending,count(*) filter(where state='banned')::int banned
      from jkc_identity.legacy l join jkc_identity.accounts a on l.account_id=a.id`)
    ).rows[0];
    check(
      summary.n === 29 &&
        summary.confirmed === 23 &&
        summary.pending === 6 &&
        summary.banned === 1,
      "status",
    );
    check(
      (await db.query("select 1 from jkc_identity.settings")).rowCount === 0,
      "empty settings",
    );
    const login = (api, i, status) => {
      const { email, password } = users[i];
      return api("auth/login", status, "POST", { email, password });
    };
    step = "first login";
    await server(url, false, async ({ api }) => {
      const a = (await login(api, 0, 200)).data;
      check(a.user.id === users[0].id, "UUID");
      await login(api, 22, 401);
      await login(api, 23, 401);
      check(
        (await api("watchlist", 200, "GET", undefined, a)).data.length === 13,
        "owner list",
      );
      await api("watchlist/000001", 200, "DELETE", undefined, a);
      await api("watchlist", 200, "POST", { fund_code: "000099" }, a);
      const edits = await target();
      const upgraded = async () =>
        !!(
          await db.query(
            "select 1 from jkc_identity.accounts where id=$1 and password_hash like '$argon2id$%'",
            [users[0].id],
          )
        ).rowCount;
      check(await upgraded(), "upgrade");
      transfer("repeat");
      check(
        (await target()) === edits && edits !== original && (await upgraded()),
        "replay",
      );
      await src.query("update profiles set nickname='变更' where id=$1", [
        users[2].id,
      ]);
      transfer("conflict");
      check((await target()) === edits, "conflict atomicity");
      await src.query("update profiles set nickname='样本2' where id=$1", [
        users[2].id,
      ]);
    });
    step = "rollback source";
    check(
      JSON.stringify(await links(src, "fund_favorites", "user_id")) ===
        original,
      "old links unchanged",
    );
    check(
      (
        await src.query(
          "select 1 from auth.users where id=$1 and encrypted_password=crypt($2,encrypted_password)",
          [users[0].id, users[0].password],
        )
      ).rowCount === 1,
      "old login intact",
    );
    console.log(
      "PASS migration 29/23/6, 97 links / 8 owners, login, replay, rollback source",
    );
  } finally {
    await src.end();
  }
}
database(migration).catch((e) => {
  console.log(
    "FAIL",
    step,
    e.name === "QaFailure" ? e.message : e.code || e.name,
  );
  process.exitCode = 1;
});
