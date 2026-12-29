#include "jkc/ingest/estimate.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <set>

namespace jkc::ingest {
namespace {
using std::string;
using std::to_string;
using Names=std::set<string>;
const std::map<string,string> indexes{
#include "index_map.inc"
};
struct Universe {
    string prior;
    Names cohort,confirmed,foreign;
    std::map<string,Basis> eligible;
};
string previous_date(Connection& db,const string& day) {
    auto r=db.exec(R"(
        WITH previous AS (SELECT max(trade_date) d FROM trade_calendar
          WHERE trade_date<$1::date AND trade_date>=$1::date-30 AND is_trading)
        SELECT d FROM previous WHERE d IS NOT NULL
          AND EXISTS(SELECT FROM trade_calendar WHERE trade_date=$1 AND is_trading)
          AND (SELECT count(*) FROM trade_calendar WHERE trade_date>d AND trade_date<$1)=$1::date-d-1
    )",{day});
    if (r.empty()) throw FeedError("calendar_gap");
    return r.get(0,"d");
}

bool cross_border(const string& name) {
    for (auto word:{"QDII","跨境","海外","美股","日经","标普","纳斯达克","恒生","港股","香港","全球","外汇"})
        if (name.find(word)!=string::npos) return true;
    return false;
}

Universe read_universe(Connection& db,const string& day) {
    Universe u;
    u.prior=previous_date(db,day);
    // Indexed exact-date joins; a copied NAV on another trading day cannot
    // establish the basis. A quarter label alone cannot date a disclosure.
    auto rows=db.exec(R"(
        SELECT h.code, h.quarter, h.report_date, h.holdings,
               f.index_code,concat(f.name,' ',f.fund_type) label, f.name IS NOT NULL AS named,
               (h.report_date BETWEEN $1::date-135 AND $1::date
                 AND h.report_date=(date_trunc('quarter',h.report_date::timestamp)+interval '3 months -1 day')::date
                 AND h.quarter=to_char(h.report_date,'YYYY"Q"Q')) AS period_ok,
               p.nav, d.nav IS NOT NULL AS official,
               coalesce(positions.matched,0) AS matched
          FROM fund_holdings h
          LEFT JOIN fund_info f ON h.code=f.code
          LEFT JOIN fund_daily p ON p.code=h.code AND p.trade_date=$2 AND p.nav_date=$2
             AND p.nav_source='lsjz' AND p.nav_type='confirmed' AND p.nav>0 AND p.nav<'Infinity'::numeric
          LEFT JOIN fund_daily d ON d.code=h.code AND d.trade_date=$1 AND d.nav_date=$1
             AND d.nav_source='lsjz' AND d.nav_type='confirmed' AND d.nav>0 AND d.nav<'Infinity'::numeric
          LEFT JOIN LATERAL (
              SELECT count(*) matched FROM fund_asset_map m
              JOIN jsonb_array_elements(CASE WHEN jsonb_typeof(h.holdings)='array'
                THEN h.holdings ELSE '[]'::jsonb END) p ON p->>'code'=m.asset_code
              WHERE m.fund_code=h.code AND m.report_date=h.report_date
                AND m.weight>0 AND jsonb_typeof(p->'pct')='number' AND p->'pct'=to_jsonb(m.weight)
          ) positions ON true
         WHERE h.holdings<>'[]'::jsonb
           AND EXISTS(SELECT FROM fund_category c WHERE c.code=h.code AND c.category IN ('LOF','ETF'))
           AND NOT EXISTS(SELECT FROM jkc_ingest_listing l WHERE l.code=h.code AND l.listed_on>$1)
         ORDER BY h.code LIMIT 10001
    )",{day,u.prior});
    if (rows.size()>10000) throw FeedError("estimate_universe_limit");
    for (std::size_t i=0;i<rows.size();++i) {
        auto code=rows.get(i,"code");
        fund_market(code);
        u.cohort.insert(code);
        if (rows.get(i,"official")=="t" && rows.get(i,"named")=="t") {
            u.confirmed.insert(code);
            continue;
        }
        if (rows.maybe(i,"period_ok")!="t" || rows.get(i,"named")!="t" || !rows.maybe(i,"nav")) continue;
        auto h=rows.json(i,"holdings");
        if (!h.is_array() || h.empty() || h.size()>10 || rows.get(i,"matched")!=to_string(h.size())) continue;
        auto index=rows.maybe(i,"index_code").value_or("");
        auto name=rows.get(i,"label");
        if (cross_border(name+index)) {u.foreign.insert(code);continue;}
        Basis b;
        b.code=code;
        b.report=rows.get(i,"report_date");
        b.nav_date=u.prior;
        b.nav=std::stod(rows.get(i,"nav"));
        auto idx=indexes.find(index);
        b.proxy=idx==indexes.end();
        b.index=b.proxy?"sh000300":idx->second;
        bool unsupported=!b.index.starts_with("sh") && !b.index.starts_with("sz");
        for (auto& p:h) {
            if (!p.is_object() || !p.contains("code") || !p.at("code").is_string()
                || !p.contains("pct") || !p.at("pct").is_number()) {unsupported=true;break;}
            auto key=p.at("code").get<string>();
            auto symbol=asset_symbol(key);
            if (symbol.empty() || symbol.starts_with("hk")) {unsupported=true;break;}
            auto label=p.contains("name") && p.at("name").is_string()?p.at("name").get<string>():"";
            b.positions.push_back({key,label,symbol,p.at("pct").get<double>()});
        }
        // A domestic index fallback cannot proxy missing foreign exchange rates.
        if (unsupported) {u.foreign.insert(code);continue;}
        u.eligible.emplace(code,std::move(b));
    }
    return u;
}

struct Collection {
    AssetSet quotes;
    int batches=0,failed=0,requested=0;
    string digest;
};
Collection collect(Context& ctx,const Job& j,const Universe& u) {
    Collection c;
    Names symbols;
    for (auto& [unused,b]:u.eligible) {
        symbols.insert(b.index);
        for (auto& p:b.positions) symbols.insert(p.symbol);
    }
    c.requested=static_cast<int>(symbols.size());
    auto it=symbols.begin();
    string raw_hashes;
    while (it!=symbols.end()) {
        string key;
        Names part;
        while (it!=symbols.end() && part.size()<200) {
            if (!key.empty()) key+=',';
            key+=*it;
            part.insert(*it++);
        }
        if (c.batches++) ctx.source.pause(120);
        try {
            auto raw=ctx.fetch(j,Feed::assets,key,6000);
            auto q=parse_assets(raw,part,ctx.now());
            raw_hashes+=sha256(raw);
            c.quotes.merge(q);
        } catch(const FeedError& e) {
            if (std::string_view(e.what())=="deadline" || std::string_view(e.what())=="http_status" ||
                std::string_view(e.what())=="source_paused") throw;
            if (++c.failed>=3) break;
        }
    }
    c.digest=sha256(raw_hashes);
    return c;
}
// Persist only independently traded, timestamped assets already in the
// market catalogue. The close is useful even if an estimate lacks coverage.
int save_closes(Connection& db,const Job& j,const AssetSet& quotes) {
    if (j.slot<at(15) || (j.slot>at(15,10) && j.slot!=at(16))) return 0;
    Json rows=Json::array();
    for (const auto& [sym,quote]:quotes)
        if (!quote.closing.is_null() && day_of(quote.at)==j.day) rows.push_back(quote.closing);
    if (rows.empty()) return 0;
    auto saved=db.exec(R"(
        WITH input AS MATERIALIZED (
            SELECT v.code,upper(v.market) market,v.close,v.change_pct,v.volume,v.ten_thousands,
                   v.amount_source,v.amount_35_cny,
                   CASE WHEN v.amount_source='qt_35_cny' THEN v.amount_35_cny
                        WHEN v.amount_source='qt_37_wan' THEN v.ten_thousands*10000 END AS amount,
                   v.at,v.captured,v.sha
              FROM jsonb_to_recordset($3::jsonb) v(code text,market text,close numeric,change_pct numeric,
                volume bigint,ten_thousands numeric,amount_source text,amount_35_cny numeric,
                at timestamptz,captured timestamptz,sha text)
              JOIN asset_master a ON a.code=v.code AND a.asset_type='stock' AND a.market=upper(v.market)
             WHERE v.at BETWEEN (($1::date+time '15:00') AT TIME ZONE 'Asia/Shanghai')
                    AND (($1::date+time '15:10') AT TIME ZONE 'Asia/Shanghai')
               AND v.volume>0 AND v.close>0 AND v.at<=v.captured AND round(v.change_pct,4)=v.change_pct
        ), written AS (
            INSERT INTO asset_daily(code,trade_date,close,change_pct,volume,amount)
            SELECT code,$1::date,close,change_pct,volume,amount FROM input ORDER BY code
            ON CONFLICT(code,trade_date) DO NOTHING RETURNING code,close,change_pct,volume,amount
        )
        INSERT INTO jkc_ingest_fact(day,kind,code,source,source_version,source_at,observed_at,quality,
                                     unit,batch_id,digest,value)
        SELECT $1::date,'asset_daily',w.code,'tencent_quote','qt-v1',i.at,i.captured,'measured',
             'CNY/percent/lots/amount_CNY',$2,i.sha,
             jsonb_build_object('close',w.close,'change_pct',w.change_pct,'volume',w.volume,
               'amount',w.amount,'market',i.market,'amount_source',i.amount_source,
               'original_amount_10000_CNY',i.ten_thousands,'original_amount_CNY',i.amount_35_cny)
          FROM written w JOIN input i USING(code)
        RETURNING code
    )",{j.day,j.batch_id(),rows.dump()});
    if (!saved.empty()) {
        auto checked=db.exec(R"(
            SELECT FROM jkc_ingest_fact f JOIN asset_daily a ON a.trade_date=f.day AND a.code=f.code
             WHERE f.day=$1 AND f.kind='asset_daily' AND f.batch_id=$2 AND f.source_at<=f.observed_at
               AND a.close=(f.value->>'close')::numeric AND a.change_pct=(f.value->>'change_pct')::numeric
               AND a.volume=(f.value->>'volume')::bigint AND a.amount IS NOT DISTINCT FROM (f.value->>'amount')::numeric
               AND (a.amount IS NULL OR a.amount>0)
               AND a.amount IS NOT DISTINCT FROM CASE f.value->>'amount_source'
                    WHEN 'qt_35_cny' THEN (f.value->>'original_amount_CNY')::numeric
                    WHEN 'qt_37_wan' THEN (f.value->>'original_amount_10000_CNY')::numeric*10000 END
        )",{j.day,j.batch_id()});
        if (saved.size()!=checked.size()) throw FeedError("asset_readback");
    }
    return static_cast<int>(saved.size());
}

struct Prior {
    Names codes;
    int slot=-1, saved=0;
    string batch;
    Second generated=0;
};
Prior existing(Connection& db,const Job& j) {
    auto record=db.exec(R"(
        SELECT p.slot,p.batch_id,extract(epoch FROM p.generated_at)::bigint generated,
               (SELECT jsonb_agg(k) FROM jsonb_object_keys(p.data) k) AS codes,
               coalesce(s.count,0) saved
         FROM jkc_ingest_estimate p
         LEFT JOIN jkc_ingest_est_slot s ON p.day=s.day AND p.batch_id=s.batch_id
         WHERE p.day=$1
    )"+(j.writer_epoch.empty()?"":prior_release(false)),{j.day});
    Prior previous;
    if (!record.empty()) {
        previous.slot=std::stoi(record.get(0,"slot"));
        previous.batch=record.get(0,"batch_id");
        previous.generated=std::stoll(record.get(0,"generated"));
        previous.saved=std::stoi(record.get(0,"saved"));
        if (record.maybe(0,"codes")) previous.codes=record.json(0,"codes").get<Names>();
    }
    return previous;
}

int save_slice(Connection& db,const Job& j,const string& stamp,const string& basis,
               const Json& data,const Json& meta) {
    if (data.empty()) return 0;
    auto key=to_string(checkpoint(j.slot));
    auto prior=db.exec("SELECT FROM jkc_ingest_est_slot WHERE day=$1 AND bucket=$2",{j.day,key});
    if (!prior.empty()) return 0;
    // Do not upsert or relabel a previous service's slice on a timestamp collision.
    auto out=db.exec(R"(
        INSERT INTO fund_est_nav(code,trade_date,est_nav,est_change_pct,holdings_contrib,
                 index_contrib,coverage,nav,snapshot_time)
        SELECT k,$1,(v->>'est_nav')::numeric,(v->>'est_change_pct')::numeric,
            (v->>'holdings_contrib')::numeric,(v->>'index_contrib')::numeric,
            (v->>'coverage')::numeric,(v->>'nav')::numeric,$2::timestamptz
          FROM jkc_ingest_estimate e CROSS JOIN LATERAL jsonb_each(e.data) z(k,v)
         WHERE e.day=$1 AND e.batch_id=$3
        ORDER BY k
    )",{j.day,stamp,j.batch_id()});
    auto check=db.exec(R"(
        SELECT count(*) n FROM jkc_ingest_estimate e CROSS JOIN LATERAL jsonb_each(e.data) z(k,v)
          JOIN fund_est_nav n ON n.code=k AND n.trade_date=$1 AND n.snapshot_time=$2::timestamptz
         WHERE e.day=$1 AND e.batch_id=$3
           AND (n.est_nav,n.est_change_pct,n.holdings_contrib,n.index_contrib,n.coverage,n.nav)
               =((v->>'est_nav')::numeric,(v->>'est_change_pct')::numeric,
                 (v->>'holdings_contrib')::numeric,(v->>'index_contrib')::numeric,
                 (v->>'coverage')::numeric,(v->>'nav')::numeric)
    )",{j.day,stamp,j.batch_id()});
    if (out.affected()!=data.size() || check.get(0,"n")!=to_string(data.size()))
        throw FeedError("estimate_slice_readback");
    db.exec(R"(
        INSERT INTO jkc_ingest_est_slot(day,bucket,generated_at,batch_id,nav_date,count,digest,meta)
        VALUES ($1,$2,$3,$4,$5,$6,$7,$8)
    )",{j.day,key,stamp,j.batch_id(),basis,to_string(data.size()),sha256(data.dump()),meta.dump()});
    return static_cast<int>(data.size());
}

Outcome persisted(const Prior& prior) {
    return {prior.codes.empty()?"confirmed":"complete",{{"published",0},{"reused",true},
            {"count",prior.codes.size()},{"batch_id",prior.batch},{"saved",0},
            {"existing_slice",prior.saved}}};
}
}

Outcome run_estimate(Context& ctx,const Job& j) {
    auto started=ctx.now();
    if ((j.kind!="estimate" && j.kind!="save_estimate") || started<j.due || started>=j.deadline ||
        day_of(started)!=j.day || second_of(started)<at(9,25) || second_of(started)>=at(23) ||
        (second_of(started)>at(11,34,59) && second_of(started)<at(13))) throw FeedError("estimate_window");
    Universe initial;
    {
        auto db=ctx.pool.acquire();
        auto current=existing(db,j);
        if (current.slot==j.slot && current.generated<=started) return persisted(current);
        if (current.slot>=j.slot || current.generated>started) throw FeedError("estimate_superseded");
        initial=read_universe(db,j.day);
    }
    Job bounded=j;
    bounded.deadline=std::min(j.deadline,started+240);
    auto q=collect(ctx,bounded,initial);
    if (ctx.stopping() || ctx.now()>=bounded.deadline) throw FeedError("estimate_timeout");
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    // Estimate and the independent 16:00 save share a generation.
    if (db.exec("SELECT pg_try_advisory_xact_lock(1246446381,1) held").get(0,"held")!="t")
        throw FeedError("estimate_busy");
    auto prev=existing(db,j);
    if (prev.slot==j.slot && prev.generated<=ctx.now()) return persisted(prev);
    if (prev.slot>=j.slot || prev.generated>started) throw FeedError("estimate_superseded");
    // Read both confirmations and disclosure inputs again after network I/O.
    auto current=read_universe(db,j.day);
    const auto generated=ctx.now();
    const auto stamp=iso_time(generated);
    std::erase_if(q.quotes,[&](const auto& p){return !current_asset(p.first,p.second.at,generated);});
    Json data=Json::object();
    for (auto& [code,b]:current.eligible) {
        if (!initial.eligible.contains(code)) continue;
        if (auto item=calculate_estimate(b,q.quotes)) {
            (*item)["generated_at"]=stamp;
            data[code]=std::move(*item);
        }
    }
    const auto& cohort=prev.codes.empty()?current.cohort:prev.codes;
    std::size_t covered=0,required=0;
    for(auto& c:cohort) {
        if (current.confirmed.contains(c)) continue;
        ++required;
        if (data.contains(c)) ++covered;
    }
    const bool confirmed=!cohort.empty() && !required && data.empty();
    Json counts={{"cohort",cohort.size()},{"required",required},{"covered",covered},
        {"confirmed",cohort.size()-required},{"unsupported",current.foreign.size()},
        {"batches",q.batches},{"failed",q.failed},{"quoted",q.quotes.size()},
        {"requested",q.requested},{"count",data.size()},{"published",0},{"saved",0}};
    counts["assets_saved"]=save_closes(db,j,q.quotes);
    if ((!confirmed && data.empty()) || (!prev.codes.empty() && covered*5<required*4)) {
        if (ctx.now()>=bounded.deadline || ctx.stopping()) throw FeedError("estimate_timeout");
        fence(db,j,ctx.now());
        tx.commit();
        return {"failed",std::move(counts),true};
    }
    if (generated<started || generated>=bounded.deadline || ctx.stopping()) throw FeedError("estimate_timeout");
    Json meta={{"source","fundf10+qt"},{"source_version","holdings-qt-v1"},{"started_at",iso_time(started)},
               {"generated_at",stamp},{"updated_at",stamp},{"trade_date",j.day},{"count",data.size()},
               {"nav_date",current.prior},{"unit","CNY/percent"},{"quote_digest",q.digest},
               {"all_confirmed",confirmed},{"batch_id",j.batch_id()}};
    auto payload=data.dump();
    auto written=db.exec(R"(
        INSERT INTO jkc_ingest_estimate(day,slot,batch_id,generated_at,data,meta)
        VALUES ($1,$2,$3,$4,$5::jsonb,$6::jsonb)
        ON CONFLICT(day) DO UPDATE SET slot=excluded.slot,batch_id=excluded.batch_id,
             generated_at=excluded.generated_at,data=excluded.data,meta=excluded.meta
        WHERE jkc_ingest_estimate.slot<excluded.slot AND jkc_ingest_estimate.generated_at<excluded.generated_at
        RETURNING batch_id
    )",{j.day,to_string(j.slot),j.batch_id(),stamp,payload,meta.dump()});
    if (written.size()!=1 || db.exec("SELECT FROM jkc_ingest_estimate WHERE day=$1 AND batch_id=$2 AND data=$3::jsonb",
                                    {j.day,j.batch_id(),payload}).empty()) throw FeedError("estimate_readback");
    counts["published"]=data.size();
    counts["batch_id"]=j.batch_id();
    counts["saved"]=save_slice(db,j,stamp,current.prior,data,meta);
    if (generated>ctx.now() || ctx.now()>=bounded.deadline || ctx.stopping()) throw FeedError("estimate_timeout");
    fence(db,j,ctx.now());
    // A visible estimate (including the all-confirmed empty slice) and
    // its immutable publication attempt must become durable together.
    Outcome outcome{confirmed?"confirmed":"complete",std::move(counts)};
    Queue::finish(db,j,ctx.now(),outcome);
    tx.commit();
    outcome.finalized=true;
    return outcome;
}
} // namespace jkc::ingest
