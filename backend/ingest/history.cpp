#include "jkc/ingest/qt.hpp"
#include "jkc/ingest/history.hpp"
#include "jkc/ingest/realtime.hpp"
#include <algorithm>
#include <cmath>
#include <set>
#include "jkc/ingest/readers.hpp"

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
const string& str(const Json& n) {return n.get_ref<const string&>();}

Json quotes_daily(const Json& rows,const string& today,bool adjusted) {
    if (!rows.is_array() || rows.empty() || rows.size()>365) throw FeedError("invalid_history");
    const auto keep=adjusted?365u:10u;
    Json bars=Json::array();
    string previous;
    for (std::size_t i=0;i<rows.size();++i) {
        auto& src=rows[i];
        if (!src.is_array() || src.size()<6) throw FeedError("bar_shape");
        const auto& day=str(src.at(0));
        if (!iso_day(day) || day<=previous || day>today) throw FeedError("bar_date");
        previous=day;
        Json row=Json::array({day});
        auto missing=[](const Json& v){return v.is_null() || v=="" || v=="-" || v=="--";};
        for (int j=1;j<=4;++j) {
            if (!adjusted && j!=2 && missing(src[j])) {row.push_back(nullptr);continue;}
            auto v=numeric(src[j]);
            if (!v || *v<=0 || *v>=100000000) throw FeedError("bar_price");
            auto token=src[j].is_string()?str(src[j]):src[j].dump();
            fixed_decimal(token,adjusted?16:12,adjusted?6:4);
            row.push_back(*v);
        }
        if (!in_ohlc_range(row[2].get<double>(),numeric(row[1]),numeric(row[3]),numeric(row[4])))
            throw FeedError("bar_range");
        if (src[5].is_null() || (!adjusted && missing(src[5]))) row.push_back(nullptr);
        else {
            auto token=src[5].is_string()?str(src[5]):src[5].dump();
            auto lots=std::stoll(fixed_decimal(token,16,0));
            if (lots>9000000000000000LL) throw FeedError("bar_volume");
            row.push_back(lots);
        }
        if (i+keep>=rows.size()) bars.push_back(std::move(row));
    }
    return bars;
}

Json parse_fallback(const Json& doc,const string& code,const string& today) {
    const auto& data=doc.at("data");
    if (!doc.at("rc").is_number_integer() || doc.at("rc")!=0 || data.at("code")!=code ||
        data.at("market")!=(fund_market(code)=="SH"?1:0) || !data.at("klines").is_array() ||
        data.at("klines").size()>10) throw FeedError("fallback_identity");
    Json raw=Json::array(),amounts=Json::array();
    for (auto& v:data.at("klines")) {
        auto cells=split(str(v),',');
        if (cells.size()<7) throw FeedError("fallback_shape");
        Json row=Json::array();
        for (int i=0;i<6;++i) {
            if (i==5 && (cells[i].empty() || cells[i]=="-" || cells[i]=="--")) row.push_back(nullptr);
            else row.push_back(string(cells[i]));
        }
        raw.push_back(std::move(row));
        if (cells[6].empty() || cells[6]=="-" || cells[6]=="--") amounts.push_back(nullptr);
        else {
            // Yuan with at most two decimals. Do not round a finer or
            // malformed observation to a false zero before checking volume.
            auto original=fixed_decimal(cells[6],16,2);
            auto amount=decimal(original);
            if (!amount || *amount>=1e14 || fixed_decimal(Json(*amount).dump(),16,2)!=original)
                throw FeedError("fallback_amount");
            amounts.push_back(*amount);
        }
    }
    auto bars=quotes_daily(raw,today,false);
    for (std::size_t i=0;i<bars.size();++i) {
        if (!amounts[i].is_null() && ((bars[i][5]==0)!=(amounts[i]==0)))
            throw FeedError("volume_conflict");
        bars[i].push_back(amounts[i]);
    }
    return bars;
}

Json parse_qt(const Json& doc,const string& code,const string& today,bool adjusted=false) {
    if (!doc.at("code").is_number_integer() || doc.at("code")!=0) throw FeedError("history_business");
    const auto& stock=doc.at("data").at(market_symbol(code));
    return quotes_daily(stock.at(adjusted?"qfqday":"day"),today,adjusted);
}

struct Collected {
    string code, error;
    Json observation,adjusted;
    string original;
};
Collected collect(Context& ctx,const Job& j,const string& code,bool adjusted) {
    Collected c{code,{},{},{},{}};
    const auto sym=market_symbol(code);
    try {
        auto raw=ctx.fetch(j,adjusted?Feed::adjusted_history:Feed::history,sym,12000);
        if (adjusted) {
            c.adjusted={{"sha256",sha256(raw)},{"at",iso_time(ctx.now())},
                        {"rows",parse_qt(strict_json(raw),code,j.day,true)}};
        } else {
            c.observation=history_observation(raw,code,ctx.now());
            if (c.observation.at("rows").back().at(0)!=j.day) c.original=std::move(raw);
        }
        return c;
    } catch (const FeedError& e) {c.error=e.what();}
      catch (const std::exception&) {c.error="history_structure";}
    if (adjusted || c.error=="source_paused" || ctx.stopping() || ctx.now()>=j.deadline ||
        ctx.source.blocked(Feed::history,ctx.now()) || ctx.source.blocked(Feed::history_fallback,ctx.now())) return c;
    try {
        auto em=(fund_market(code)=="SH"?"1.":"0.")+code;
        auto raw=ctx.fetch(j,Feed::history_fallback,em,8000);
        c.observation=history_observation(raw,code,ctx.now(),true);
    } catch (const std::exception&) {}
    return c;
}

std::optional<std::size_t> store_adjusted(Connection& db,const Job& j,const Collected& c) {
    const auto& bars=c.adjusted.at("rows");
    auto changed=db.exec(R"(
        INSERT INTO jkc_ingest_adjusted(code,day,as_of,close,source,sha256)
        SELECT $1::text,(v->>0)::date,$2::date,(v->>2)::numeric,'tencent_qfq',$3
        FROM jsonb_array_elements($4::jsonb) v
        JOIN trade_calendar t ON t.trade_date=(v->>0)::date AND t.is_trading WHERE (v->>5)::bigint>0
          AND (SELECT a.close FROM jkc_ingest_adjusted a WHERE a.code=$1 AND a.day=(v->>0)::date
                AND a.as_of<=$2::date ORDER BY a.as_of DESC LIMIT 1) IS DISTINCT FROM (v->>2)::numeric
        ON CONFLICT(code,day,as_of) DO NOTHING
    )",{c.code,j.day,str(c.adjusted.at("sha256")),bars.dump()});
    auto verified=db.exec(R"(
        SELECT count(*) n,count(*) FILTER (WHERE a.close=(v->>2)::numeric) verified
          FROM jsonb_array_elements($3::jsonb) v
          JOIN trade_calendar t ON t.trade_date=(v->>0)::date AND t.is_trading
          LEFT JOIN LATERAL (
            SELECT close FROM jkc_ingest_adjusted x
             WHERE x.code=$1 AND x.day=(v->>0)::date AND x.as_of<=$2::date
             ORDER BY x.as_of DESC LIMIT 1
          ) a ON true
         WHERE (v->>5)::bigint>0
    )",{c.code,j.day,bars.dump()});
    if (verified.get(0,"n")=="0" && !changed.affected()) return {};
    if (verified.get(0,"n")!=verified.get(0,"verified")) throw FeedError("adjusted_readback");
    // Store the observation basis even if not a single adjusted price changed.
    // A restart can then skip this code without rewriting its older vintages.
    auto recorded=db.exec(R"(
        INSERT INTO jkc_ingest_adjusted_check(day,code,batch_id,captured_at,sha256,changed)
        VALUES($1,$2,$3,$4,$5,$6) ON CONFLICT(day,code) DO NOTHING
    )",{j.day,c.code,j.batch_id(),str(c.adjusted.at("at")),str(c.adjusted.at("sha256")),
        std::to_string(changed.affected())});
    if (recorded.affected()!=1) throw FeedError("adjusted_progress");
    return changed.affected();
}
std::size_t store_bars(Connection& db,const Job& j,const Collected& c) {
    // A missing volume can support an independent dated bar, an explicit zero cannot.
    // History-only payloads never manufacture the target date. A zero signal is kept
    // in the evidence journal, with no trade or verified-zero daily row.
    auto& o=c.observation;
    auto bars=o.at("rows").dump();
    Params p={c.code,bars,str(o.at("source")),j.batch_id()};
    auto inserted=db.exec(R"(
        WITH bars AS (
          SELECT (v->>0)::date d, (v->>1)::numeric o, (v->>2)::numeric c, (v->>3)::numeric h,
                (v->>4)::numeric l, (v->>5)::bigint vol, (v->>6)::numeric a
          FROM jsonb_array_elements($2::jsonb) v WHERE (v->>5)::bigint IS DISTINCT FROM 0
        )
        INSERT INTO fund_daily(code,trade_date,open,close,high,low,volume,amount,data_source,fetch_batch_id,
             suspension_status,nav_type,created_at,updated_at)
        SELECT $1::varchar(6),d,o,c,h,l,vol,a,$3::varchar(20),$4::varchar(36),
            CASE WHEN vol>0 THEN 'trading' ELSE 'unknown' END,NULL,clock_timestamp(),clock_timestamp()
        FROM bars JOIN trade_calendar t ON t.trade_date=d AND t.is_trading
        ORDER BY d
        ON CONFLICT(code,trade_date) DO UPDATE SET
          open=excluded.open,close=excluded.close,high=excluded.high,low=excluded.low,
          volume=excluded.volume,amount=excluded.amount,
          data_source=excluded.data_source,fetch_batch_id=excluded.fetch_batch_id,
          suspension_status=excluded.suspension_status,
          premium_rate=CASE WHEN fund_daily.nav>0 AND fund_daily.nav<'Infinity'::numeric
                            AND fund_daily.nav_date<=fund_daily.trade_date AND fund_daily.nav_type='confirmed'
                            THEN round((excluded.close/fund_daily.nav-1)*100,4) END,
          updated_at=clock_timestamp()
        WHERE fund_daily.suspension_status IS DISTINCT FROM 'suspended'
          AND fund_daily.close IS NULL AND fund_daily.open IS NULL AND fund_daily.high IS NULL AND fund_daily.low IS NULL
          AND (fund_daily.volume IS NULL OR fund_daily.volume=0)
          AND (fund_daily.amount IS NULL OR fund_daily.amount=0)
          AND (fund_daily.turnover_rate IS NULL OR fund_daily.turnover_rate=0)
          AND ((fund_daily.data_source IS NULL AND fund_daily.fetch_batch_id IS NULL)
            OR (fund_daily.data_source='verified_zero' AND excluded.volume>0
                AND fund_daily.suspension_status='unknown' AND fund_daily.volume=0 AND fund_daily.amount=0
                AND nullif(btrim(fund_daily.fetch_batch_id),'') IS NOT NULL))
        RETURNING trade_date
    )",p);
    auto checked=db.exec(R"(
        SELECT count(*) AS n FROM fund_daily d JOIN jsonb_array_elements($2::jsonb) v
          ON d.trade_date=(v->>0)::date AND d.code=$1
         WHERE d.fetch_batch_id=$4 AND d.data_source=$3 AND d.close=(v->>2)::numeric
           AND d.volume IS NOT DISTINCT FROM (v->>5)::bigint AND d.open IS NOT DISTINCT FROM (v->>1)::numeric
           AND d.high IS NOT DISTINCT FROM (v->>3)::numeric AND d.low IS NOT DISTINCT FROM (v->>4)::numeric
           AND d.amount IS NOT DISTINCT FROM (v->>6)::numeric
    )",p);
    if (std::stoul(checked.get(0,"n"))!=inserted.size()) throw FeedError("history_readback");
    for (std::size_t i=0;i<inserted.size();++i)
        if (const auto date=inserted.get(i,"trade_date"); date<j.day && midnight(j.day)-midnight(date)<=7*86400)
            signal(db,date,c.code,"daily");
    return inserted.size();
}
} // namespace

Json history_observation(View body,const string& code,Second captured,bool fallback) {
    auto doc=strict_json(body);
    auto today=day_of(captured);
    if (second_of(captured)<at(15)) throw FeedError("history_time");
    auto rows=fallback?parse_fallback(doc,code,today):parse_qt(doc,code,today);
    return {{"source",fallback?"eastmoney_kline":"tencent_kline"},{"at",iso_time(captured)},
            {"sha256",sha256(body)},{"code",code},{"market",fund_market(code)},
            {"unit",fallback?"lots/price_CNY/amount_CNY":"lots/price_CNY"},{"rows",std::move(rows)}};
}

bool retain_original(Connection& db,const Json& o,View body) {
    if (body.empty() || body.size()>4194304 || sha256(body)!=str(o.at("sha256")))
        throw FeedError("source_digest");
    auto day=day_of(parse_time(str(o.at("at"))));
    db.exec("SELECT pg_advisory_xact_lock(4041, 2412)");
    auto stored=db.exec(R"(
        INSERT INTO jkc_ingest_original(day,source,sha256,captured_at,body)
        SELECT $1::date,$2,$3,$4,convert_to($5::text,'UTF8')
        WHERE (SELECT coalesce(sum(octet_length(body)),0) FROM jkc_ingest_original
                WHERE day=$1::date)+octet_length(convert_to($5::text,'UTF8'))<=25165824
        ON CONFLICT DO NOTHING
    )",{day,str(o.at("source")),str(o.at("sha256")),str(o.at("at")),string(body)});
    if (stored.affected()==0 &&
        db.exec("SELECT FROM jkc_ingest_original WHERE day=$1 AND source=$2 AND sha256=$3 AND body=convert_to($4::text,'UTF8')",
                {day,str(o.at("source")),str(o.at("sha256")),string(body)}).empty()) return false;
    return true;
}
void store_original(Connection& db,const Json& o,View body) {
    if (!retain_original(db,o,body)) throw FeedError("evidence_budget");
}

void store_observation(Connection& db,const Json& o) {
    auto date=day_of(parse_time(str(o.at("at"))));
    db.exec(R"(
        INSERT INTO jkc_ingest_observation(day,code,market,source,unit,taken_at,sha256,sample)
        VALUES($1,$2,$3,$4,$5,$6,$7,$8)
        ON CONFLICT(day,code,source,sha256) DO NOTHING
    )",{date,str(o.at("code")),str(o.at("market")),str(o.at("source")),str(o.at("unit")),
        str(o.at("at")),str(o.at("sha256")),o.dump()});
}

Outcome run_history(Context& ctx,const Job& j) {
    if ((j.kind!="history" && j.kind!="adjusted") || day_of(ctx.now())!=j.day ||
        second_of(ctx.now())<at(15)) throw FeedError("history_window");
    auto roster=observe(ctx,j);
    const auto all=roster.all.size();
    bool adjusted=j.kind=="adjusted";
    std::vector<string> codes;
    {
        auto db=ctx.pool.acquire();
        auto done=db.exec(adjusted?
            "SELECT code FROM jkc_ingest_adjusted_check WHERE day=$1":
            "SELECT DISTINCT code FROM jkc_ingest_observation WHERE day=$1 AND source IN ('tencent_kline','eastmoney_kline')",
            {j.day});
        for (std::size_t i=0;i<done.size();++i) roster.all.erase(done.get(i,"code"));
        codes.assign(roster.all.begin(),roster.all.end());
    }
    std::size_t failed=0,written=0,priced=0,past=0,zero=0,fallback=0,raw_skipped=0;
    const std::size_t concurrency=adjusted?3:6;
    auto begin=ctx.now();
    std::size_t offset=0;
    Readers readers(std::min(codes.size(),concurrency));
    int silent_waves=0;
    while (silent_waves<3 && offset<codes.size() && ctx.now()<std::min(j.deadline,begin+600) && !ctx.stopping() &&
           !ctx.source.blocked(Feed::history,ctx.now())) {
        auto size=std::min(codes.size()-offset,concurrency);
        std::vector<Collected> batch(size);
        if (offset) ctx.source.pause(150);
        readers.run([&](std::size_t i) {
            if (i<size) batch[i]=collect(ctx,j,codes[offset+i],adjusted);
        });
        if (ctx.stopping()) throw FeedError("stopping");
        const auto previous_failures=failed;
        auto db=ctx.pool.acquire();
        Transaction tx(db);
        fence(db,j,ctx.now());
        for (auto& c:batch) {
            if (adjusted?c.adjusted.is_null():c.observation.is_null()) {
                issue(db,j,c.code,adjusted?"adjusted":"history",c.error);
                ++failed;
                continue;
            }
            if (adjusted) {
                auto changed=store_adjusted(db,j,c);
                if (!changed) {
                    issue(db,j,c.code,"adjusted","no_dated_trade");
                    ++failed;
                    continue;
                }
                written+=*changed;
            } else {
                // Preserve limited raw bytes for active possible zeroes first.
                // Long-inactive instruments still keep their normalized rows.
                if (!c.original.empty() && roster.active.contains(c.code) &&
                    !retain_original(db,c.observation,c.original)) {
                    ++raw_skipped;
                    issue(db,j,c.code,"history_raw","evidence_budget");
                }
                store_observation(db,c.observation);
                written+=store_bars(db,j,c);
                auto& last=c.observation.at("rows").back();
                if (c.observation.at("source")=="eastmoney_kline") ++fallback;
                if (last[0]!=j.day) ++past;
                else if (last[5]==0) ++zero;
                else ++priced;
            }
            resolved(db,j,c.code,adjusted?"adjusted":"history");
        }
        fence(db,j,ctx.now());
        tx.commit();
        silent_waves=failed-previous_failures==size && std::all_of(batch.begin(),batch.end(),[&](const auto& c) {
            return c.error=="transport" || c.error=="http_status" || c.error=="timeout";
        })?silent_waves+1:0;
        offset+=size;
    }
    auto unattempted=codes.size()-offset;
    Json counts={{"universe",all},{"committed_before",all-codes.size()},{"requested",codes.size()},
        {"unattempted",unattempted},{"failed",failed},{"raw_skipped",raw_skipped},
        {"written_rows",written},{"same_day_priced",priced},{"zero_volume",zero},
        {"history_only",past},{"fallback",fallback},{"absent_categories",roster.absent_categories}};
    auto db=ctx.pool.acquire();
    auto pending=db.exec("SELECT count(*) n FROM jkc_ingest_issue WHERE kind=$1 AND day=$2 "
                         "AND source='history_raw' AND resolved_at IS NULL",{j.kind,j.day});
    auto missing=std::stoul(pending.get(0,"n"));
    counts["missing_raw"]=missing;
    bool partial=failed || unattempted || roster.absent_categories || missing;
    bool blocked=ctx.source.blocked(Feed::history,ctx.now());
    counts["blocked_sources"]=int(blocked);
    return {partial?"partial":"complete",counts,!blocked && bool(failed || unattempted)};
}
} // namespace jkc::ingest
