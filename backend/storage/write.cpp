#include "archive_plan.hpp"

namespace jkc::archive {
namespace {
// Compare the same existing values in the conflict branch as in the evidence
// screen. An implicit legacy "trading" is eligible only for a bare lsjz NAV.
// No row with a real price can be converted to verified_zero.
constexpr auto upsert = R"SQL(
WITH incoming AS (
    SELECT r.*, CASE WHEN r.close>0 AND r.nav>0 AND r.nav_date<=r.trade_date
                     THEN round((r.close-r.nav)*100/r.nav,4) END AS premium
    FROM jsonb_to_recordset($1::jsonb) AS r(
        code varchar(6), trade_date date, close numeric(12,4), volume bigint, amount numeric(16,2),
        nav numeric(12,4), nav_date date, nav_source text, data_source text,
        suspension_status text, fetch_batch_id varchar(36))
)
INSERT INTO fund_daily AS d(code,trade_date,close,volume,amount,nav,nav_date,nav_source,nav_type,
    premium_rate,data_source,suspension_status,fetch_batch_id)
SELECT code,trade_date,close,volume,amount,nav,nav_date,nav_source,'confirmed',
       premium,data_source,suspension_status,fetch_batch_id
FROM incoming ORDER BY code
ON CONFLICT (code,trade_date) DO UPDATE SET
    close=excluded.close, volume=excluded.volume, amount=excluded.amount,
    nav=excluded.nav, nav_date=excluded.nav_date, nav_source=excluded.nav_source,
    nav_type=excluded.nav_type, premium_rate=excluded.premium_rate,
    data_source=excluded.data_source, suspension_status=excluded.suspension_status,
    fetch_batch_id=excluded.fetch_batch_id, updated_at=clock_timestamp()
WHERE (
    (excluded.data_source='verified_zero' AND d.open IS NULL AND d.high IS NULL
      AND d.low IS NULL AND d.close IS NULL AND d.premium_rate IS NULL AND d.change_pct IS NULL
      AND coalesce(d.volume,0)=0 AND coalesce(d.amount,0)=0 AND coalesce(d.turnover_rate,0)=0
      AND (d.suspension_status IS NULL OR d.suspension_status='unknown' OR
        (d.suspension_status='trading' AND d.nav_type='confirmed' AND d.nav_source='lsjz'
         AND d.nav_date=d.trade_date AND d.nav>0 AND d.nav<'Infinity'::numeric
         AND d.volume IS NULL AND d.amount IS NULL AND d.turnover_rate IS NULL
         AND d.float_share IS NULL AND d.total_share IS NULL
         AND d.data_source IS NULL AND d.fetch_batch_id IS NULL)))
    OR
    (excluded.data_source<>'verified_zero' AND excluded.close>0
      AND d.suspension_status IS DISTINCT FROM 'suspended'
      AND (d.close IS NULL OR
           (d.close=excluded.close AND d.volume IS NOT DISTINCT FROM excluded.volume
            AND d.amount IS NOT DISTINCT FROM excluded.amount AND d.data_source=excluded.data_source))
      AND (d.volume IS NULL OR d.volume=0 OR d.volume=excluded.volume)
      AND (d.amount IS NULL OR d.amount=0 OR d.amount=excluded.amount))
)
AND (d.nav IS NULL OR d.nav_type IS DISTINCT FROM 'confirmed' OR d.nav_date<excluded.nav_date
     OR (d.nav_date=excluded.nav_date AND d.nav=excluded.nav))
AND (d.fetch_batch_id IS NULL OR
    (d.close,d.volume,d.amount,d.nav,d.nav_date,d.nav_source,d.nav_type,d.premium_rate,
     d.data_source,d.suspension_status) IS DISTINCT FROM
    (excluded.close,excluded.volume,excluded.amount,excluded.nav,excluded.nav_date,
     excluded.nav_source,excluded.nav_type,excluded.premium_rate,excluded.data_source,excluded.suspension_status))
RETURNING code
)SQL";

constexpr auto readback = R"SQL(
WITH input AS (
    SELECT * FROM jsonb_to_recordset($1::jsonb) AS r(
        code varchar(6), trade_date date, close numeric, volume bigint, amount numeric,
        nav numeric, nav_date date, nav_source text, data_source text, suspension_status text,
        fetch_batch_id text, original jsonb, changed boolean)
)
SELECT count(*) AS verified
FROM input r JOIN fund_daily d USING(code,trade_date)
WHERE nullif(btrim(d.fetch_batch_id),'') IS NOT NULL
  AND d.fetch_batch_id=CASE WHEN r.changed THEN r.fetch_batch_id ELSE r.original->>'fetch_batch_id' END
  AND (d.open,d.high,d.low,d.turnover_rate,d.float_share,d.total_share,d.change_pct)
      IS NOT DISTINCT FROM
      ((r.original->>'open')::numeric,(r.original->>'high')::numeric,(r.original->>'low')::numeric,
       (r.original->>'turnover_rate')::numeric,(r.original->>'float_share')::numeric,
       (r.original->>'total_share')::numeric,(r.original->>'change_pct')::numeric)
  AND (d.close,d.volume,d.amount,d.nav,d.nav_date,d.nav_source,d.data_source,d.suspension_status)
       IS NOT DISTINCT FROM
      (r.close,r.volume,r.amount,r.nav,r.nav_date,r.nav_source,r.data_source,r.suspension_status)
  AND (d.nav IS NULL OR
       (d.nav_type='confirmed' AND d.nav_date<=d.trade_date AND d.nav>0 AND d.nav<'Infinity'::numeric))
  AND ((d.data_source='verified_zero' AND d.close IS NULL AND d.open IS NULL
        AND d.high IS NULL AND d.low IS NULL AND d.premium_rate IS NULL AND d.change_pct IS NULL
        AND d.volume=0 AND d.amount=0 AND coalesce(d.turnover_rate,0)=0
        AND d.suspension_status='unknown')
    OR (d.close>0 AND d.close<'Infinity'::numeric
        AND ((d.data_source IN ('tencent_kline','eastmoney_kline','akshare') AND (d.volume IS NULL OR d.volume>0))
            OR (d.data_source='qt_close' AND d.volume>0))
        AND d.premium_rate IS NOT DISTINCT FROM round((d.close-d.nav)*100/nullif(d.nav,0),4)))
)SQL";
} // namespace

void write_verified(Connection& db, const Plan& p) {
    if (!p.writable() || p.prices.size()*100<p.expected.size()*95 ||
        p.records.empty() || p.records.size()+p.missing.size()!=p.expected.size())
        throw std::logic_error("unverified archive");
    auto result=db.exec(upsert,{p.records.dump()});
    Codes changed;
    for (std::size_t i=0;i<result.size();++i) changed.insert(result.get(i,"code"));
    auto rows=p.records;
    for (auto& row:rows) {
        const auto& code=row.at("code").get_ref<const std::string&>();
        row["changed"]=changed.erase(code)>0;
        row["original"]=p.origin.at(code);
    }
    if (!changed.empty()) throw std::runtime_error("out-of-plan daily row");
    auto read=db.exec(readback,{rows.dump()});
    if (read.get(0,"verified")!=std::to_string(p.records.size()))
        throw std::runtime_error("daily row verification failed");
}
} // namespace jkc::archive
