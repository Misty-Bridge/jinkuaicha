-- Only on a new private identity database with formula and operations schemas.
-- A separate, offline publisher may replace the eleven public columns atomically.
CREATE TABLE jkc_ops.fund_projection(
 code text PRIMARY KEY CHECK(code ~ '^[0-9]{6}$'), trade_date date NOT NULL,
 close numeric, nav numeric, premium_rate numeric, turnover_rate numeric,
 change_pct numeric, amount numeric, volume numeric, nav_date date, nav_type text
);
GRANT USAGE ON SCHEMA public,jkc_identity,jkc_ops,jkc_formula TO jkc_modules;
GRANT SELECT(id,state,role,nickname) ON jkc_identity.accounts TO jkc_modules;
GRANT SELECT(account_id,digest,expires_at) ON jkc_identity.sessions TO jkc_modules;
GRANT SELECT(account_id) ON jkc_identity.account_closures TO jkc_modules;
GRANT SELECT,INSERT,UPDATE,DELETE ON jkc_formula.groups,jkc_formula.formulas,jkc_ops.alerts TO jkc_modules;
GRANT SELECT(id,action,status,created_at) ON jkc_ops.audit TO jkc_modules;
GRANT SELECT(code,trade_date,close,nav,premium_rate,turnover_rate,change_pct,amount,volume,nav_date,nav_type)
 ON jkc_ops.fund_projection TO jkc_modules;
