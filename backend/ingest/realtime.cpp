#include "jkc/ingest/qt.hpp"
#include "jkc/price_evidence.hpp"
#include "jkc/ingest/trade.hpp"
#include "jkc/ingest/realtime.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;

Json field(const std::vector<View>& fields,std::size_t i) {
    if (i>=fields.size() || fields[i].empty() || fields[i]=="-" || fields[i]=="--") return nullptr;
    auto parsed=decimal(fields[i]);
    if (!parsed && i==4) throw FeedError("quote_number");
    if (!parsed) return nullptr;
    return *parsed;
}
bool positive(const Json& row,const char* key) {
    return row.contains(key) && row.at(key).is_number() && row.at(key)>0;
}
bool source_ok(Second observed,const Job& j,Second generated,Second now) {
    auto s=second_of(observed);
    return day_of(observed)==j.day && quote_source_window(s) &&
           (j.slot>=at(15))==(s>=at(15)) && (j.slot>=at(13))==(s>=at(13)) &&
           observed<=generated+30 && observed<=now+30 &&
           (j.slot>=at(15) || now-observed<=360);
}
Json previous(Connection& db,const Job& j) {
    auto prior=db.exec(R"(
        SELECT meta,quotes FROM jkc_ingest_quote p WHERE day=$1
    )"+(j.writer_epoch.empty()?"":prior_release(true))+R"(
        ORDER BY generated_at DESC LIMIT 1 FOR UPDATE OF p
    )",{j.day});
    if (prior.empty()) return nullptr;
    return {{"quotes",prior.json(0,"quotes")},{"meta",prior.json(0,"meta")}};
}
struct ClosingProof {
    Json parts=Json::array();
    std::vector<std::pair<std::size_t,string>> bytes;
    std::size_t total=0;
    void add(string&& body,Second captured,const string& symbols) {
        // Source bytes may be GB18030. The digest is over the original wire
        // representation after transport decompression, never the decoded text.
        std::size_t i=parts.size();
        parts.push_back({{"part",i},{"sha256",sha256(body)},{"captured_at",iso_time(captured)},
            {"observed_at",iso_time(captured)},{"request_digest",sha256(symbols)},{"bytes",body.size()},{"retained",false}});
        if (body.empty() || body.size()>262144 || total+body.size()>3*1024*1024) return;
        total+=body.size();
        bytes.emplace_back(i,std::move(body));
    }
    std::size_t persist(Connection& db,const Job& j,Json& meta) {
        db.exec("SELECT pg_advisory_xact_lock(4041, 2412)");
        auto limits=db.exec(R"(
            SELECT coalesce(sum(octet_length(body)),0) total,
                   coalesce(sum(octet_length(body)) FILTER(WHERE source='tencent_quote'),0) qt
              FROM jkc_ingest_original WHERE day=$1
        )",{j.day});
        auto used=std::stoul(limits.get(0,"total")),qt=std::stoul(limits.get(0,"qt"));
        std::size_t kept=0;
        for (const auto& [n,b]:bytes) {
            auto& part=parts.at(n);
            bool allow_new=used+b.size()<=24*1024*1024 && qt+b.size()<=10*1024*1024;
            constexpr char digits[]="0123456789abcdef";
            string hex;
            hex.reserve(b.size()*2);
            for (unsigned char c:b) {hex+=digits[c>>4];hex+=digits[c&15];}
            Params params={j.day,part.at("sha256").get<string>(),part.at("captured_at").get<string>(),std::move(hex)};
            bool inserted=false;
            if (allow_new) {
                auto written=db.exec(R"(
                    INSERT INTO jkc_ingest_original(day,source,sha256,captured_at,source_version,body)
                    VALUES($1,'tencent_quote',$2,$3,'qt-v1',decode($4,'hex'))
                    ON CONFLICT DO NOTHING
                    RETURNING encode(sha256(body),'hex') AS digest
                )",params);
                if (!written.empty()) {
                    if (written.get(0,"digest")!=*params.at(1)) throw FeedError("source_digest");
                    used+=b.size();qt+=b.size();inserted=true;
                }
            }
            if (!inserted) {
                auto existing=db.exec(R"(
                    SELECT extract(epoch FROM captured_at)::bigint first_capture FROM jkc_ingest_original
                      WHERE day=$1 AND source='tencent_quote' AND sha256=$2 AND source_version='qt-v1'
                        AND captured_at<=$3::timestamptz AND body=decode($4,'hex')
                )",params);
                if (existing.empty()) {
                    if (!allow_new) continue;
                    throw FeedError("source_digest");
                }
                part["captured_at"]=iso_time(std::stoll(existing.get(0,"first_capture")));
            }
            part["reused"]=!inserted;
            part["retained"]=true;
            ++kept;
        }
        meta["original"]={{"source","tencent_quote"},{"source_version","qt-v1"},
            {"unit","CNY/lots/amount_10000_CNY"},{"amount_35_unit","CNY"},{"amount_37_unit","10000 CNY"},
            {"zone","Asia/Shanghai"},{"parts",std::move(parts)}};
        meta["raw_retained"]=kept;
        auto skipped=meta.at("original").at("parts").size()-kept;
        meta["raw_skipped"]=skipped;
        return skipped;
    }
};
bool usable_prior(const Json& prior,const Job& j,const Roster& roster) {
    if (!prior.is_object()) return false;
    const auto& m=prior.at("meta");
    const auto& quotes=prior.at("quotes");
    if (m.at("phase")!="closing" || m.at("trade_date")!=j.day || m.at("count")!=quotes.size() ||
        !meets95(m.at("tradable_active").get<std::size_t>(),m.at("expected").get<std::size_t>()))
        return false;
    std::size_t still_traded=0;
    for (const auto& code:roster.active) {
        auto q=quotes.find(code);
        if (q!=quotes.end() && traded(*q)) ++still_traded;
    }
    return meets95(still_traded,roster.active.size());
}
// A mixed version transition can replace whole-wan amounts by the better
// yuan column. A change smaller than one coarse unit is then inconclusive;
// a decrease of a whole unit or in equally precise values is still a loss.
bool amount_regression(const Json& prior,const Json& next,trade::Evidence old) {
    const auto& before=trade::field(prior,"realtime_amount");
    const auto& after=trade::field(next,"realtime_amount");
    if (!trade::number(before) || old==trade::Evidence::rounded) return false;
    if (!trade::number(after)) return true;
    if (after>=before) return false;
    const auto& source=trade::field(prior,"amount_source");
    const bool coarse=source=="qt_37_wan" ||
        (source.is_null() && trade::field(prior,"fetch_source")=="tencent");
    return !coarse || trade::field(next,"amount_source")!="qt_35_cny" ||
           before.get<double>()-after.get<double>()>=10000;
}
}

Roster observe(Context& ctx,const Job& j) {
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    auto valid=db.exec(R"(
        SELECT count(*) FILTER(WHERE category='ETF') etf,count(*) FILTER(WHERE category='LOF') lof,
               count(*) FILTER(WHERE code!~'^[15][0-9]{5}$') malformed,count(*) n
          FROM fund_category WHERE category IN ('LOF','ETF')
    )");
    if (valid.get(0,"etf")=="0" || valid.get(0,"lof")=="0" || valid.get(0,"malformed")!="0" ||
        std::stoul(valid.get(0,"n"))>10000) throw FeedError("invalid_roster");
    if (db.exec("SELECT FROM trade_calendar WHERE trade_date=$1 AND is_trading",{j.day}).empty())
        throw FeedError("not_open");
    // Compare identities, not board counts. A removed code or a simultaneous
    // board swap stays in the denominator until independently retired. A new
    // installation without prior witnesses cannot invent a previous roster.
    db.exec(R"(
        WITH previous AS (
          SELECT max(day) AS day FROM jkc_ingest_roster WHERE day<$1 AND day>=$1::date-30
        ), members AS (
          SELECT code,category FROM fund_category WHERE category IN ('LOF','ETF')
          UNION ALL SELECT code,category FROM jkc_ingest_roster r
            JOIN previous p USING(day)
            WHERE NOT EXISTS(SELECT FROM jkc_ingest_roster WHERE day=$1)
        )
        INSERT INTO jkc_ingest_roster(day,code,category)
        SELECT $1::date,code,category FROM members ORDER BY code,category ON CONFLICT DO NOTHING
    )",{j.day});
    db.exec(R"(
        INSERT INTO jkc_ingest_issue(day,kind,code,source,reason)
        SELECT r.day,'roster',r.code,r.category,
          CASE WHEN EXISTS(SELECT FROM fund_category b WHERE b.code=r.code AND b.category IN ('ETF','LOF'))
               THEN 'board_change' ELSE 'member_missing' END
         FROM jkc_ingest_roster r LEFT JOIN fund_category c USING(code,category)
         WHERE r.day=$1 AND c.code IS NULL
        ON CONFLICT(day,kind,code,source) DO UPDATE SET reason=excluded.reason,
            resolved_at=NULL,updated_at=clock_timestamp(),attempts=jkc_ingest_issue.attempts+1
          WHERE jkc_ingest_issue.resolved_at IS NOT NULL OR jkc_ingest_issue.reason<>excluded.reason
    )",{j.day});
    db.exec(R"(
        UPDATE jkc_ingest_issue i SET resolved_at=clock_timestamp()
          FROM fund_category c WHERE i.kind='roster' AND i.day=$1 AND i.resolved_at IS NULL
            AND i.code=c.code AND i.source=c.category
    )",{j.day});
    auto rows=db.exec(R"(
        WITH prior AS MATERIALIZED (
            SELECT trade_date FROM trade_calendar WHERE trade_date<$1::date AND is_trading
            ORDER BY trade_date DESC LIMIT 5
        ), known AS (
            SELECT r.code,count(*) FILTER(WHERE c.code IS NULL) AS absent
              FROM jkc_ingest_roster r LEFT JOIN fund_category c USING(code,category)
              WHERE r.day=$1::date GROUP BY r.code
        )
        SELECT k.code,k.absent,(SELECT count(*) FROM prior) AS n,
            (SELECT count(*) FROM trade_calendar WHERE trade_date>=(SELECT min(trade_date) FROM prior)
                  AND trade_date<$1::date)=$1::date-(SELECT min(trade_date) FROM prior) AS complete_calendar,
            (coalesce(f.name,'') NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
             AND (l.listed_on IS NULL OR l.listed_on<=$1::date)) eligible,
            EXISTS(SELECT FROM fund_daily d JOIN prior p USING(trade_date)
              WHERE d.code=k.code AND )"+dated_trade_sql+R"() active
          FROM known k LEFT JOIN fund_info f ON f.code=k.code
          LEFT JOIN jkc_ingest_listing l ON l.code=k.code ORDER BY k.code
    )",{j.day});
    if (rows.empty() || rows.get(0,"n")!="5") throw FeedError("activity_baseline");
    if (rows.get(0,"complete_calendar")!="t") throw FeedError("calendar_gap");
    Roster roster;
    for (std::size_t i=0;i<rows.size();++i) {
        auto c=rows.get(i,"code");
        roster.all.insert(c);
        roster.absent_categories+=std::stoul(rows.get(i,"absent"));
        if (rows.get(i,"eligible")=="t") {
            roster.eligible.insert(c);
            if (rows.get(i,"active")=="t") roster.active.insert(c);
        }
    }
    fence(db,j,ctx.now());
    tx.commit();
    return roster;
}

Outcome run_roster(Context& ctx,const Job& j) {
    if (j.kind!="roster" || day_of(ctx.now())!=j.day) throw FeedError("roster_window");
    auto r=observe(ctx,j);
    auto db=ctx.pool.acquire();
    auto rows=db.exec(R"(
        SELECT r.category,count(*) expected,count(c.code) present FROM jkc_ingest_roster r
        LEFT JOIN fund_category c USING(code,category)
        WHERE r.day=$1 GROUP BY r.category ORDER BY r.category
    )",{j.day});
    Json counts={{"count",r.all.size()},{"active",r.active.size()},
                 {"eligible",r.eligible.size()},{"absent_categories",r.absent_categories}};
    for(std::size_t i=0;i<rows.size();++i)
        counts[rows.get(i,"category")]={{"witnessed",std::stoi(rows.get(i,"expected"))},
                                       {"present",std::stoi(rows.get(i,"present"))}};
    bool partial=rows.size()!=2 || r.absent_categories || r.active.empty();
    return {partial?"partial":"complete",std::move(counts),partial};
}

bool traded(const Json& q) {return trade::priced(trade::inspect(q,true));}

Json qt_rows(View bytes,const std::set<string>& requested) {
    auto raw=decode_page(bytes);
    Json rows=Json::object();
    for (auto line:split(raw,';')) {
        auto expr=trim(line);
        if (expr.empty() || expr.starts_with("v_pv_none_match=")) continue;
        if (expr.size()<13 || !expr.starts_with("v_") || expr.substr(10,2)!="=\"" ||
            expr.back()!='"') throw FeedError("quote_envelope");
        auto code=expr.substr(4,6);
        if (!requested.contains(code) || expr.substr(2,8)!=market_symbol(code) || rows.contains(code))
            throw FeedError("quote_symbol");
        auto cells=split(View(expr).substr(12,expr.size()-13),'~');
        if (cells.size()>=3 && cells[2]!=code) throw FeedError("quote_identity");
        QtTrade trade;
        Json prior;
        try {
            if (cells.size()<33) throw FeedError("quote_short");
            trade=qt_trade(cells);
            prior=field(cells,4);
        } catch (const FeedError&) {
            // A syntactically identified bad record counts as a response,
            // never as an eligible price or a verified absence of trades.
            rows[code]={{"code",code},{"market",fund_market(code)},{"fetch_source","tencent"},
                        {"rejected",true}};
            continue;
        }
        auto maybe=[](const auto& value)->Json {return value?Json(*value):Json(nullptr);};
        Json q={{"code",code},{"market",fund_market(code)},{"name",trim(cells[1])},
            {"fetch_source","tencent"},{"realtime_price",maybe(trade.price)},{"prev_close",prior},
            {"open",maybe(trade.open)},{"volume",maybe(trade.lots)},{"change_pct",field(cells,32)},
            {"high",maybe(trade.high)},{"low",maybe(trade.low)},{"realtime_amount",trade.amount()},
            {"amount_source",trade.amount_source},{"amount_35_cny",maybe(trade.yuan)},
            {"amount_37_wan",maybe(trade.wan)},
            {"turnover_rate",field(cells,38)},{"amplitude",field(cells,43)},
            {"float_market_cap",field(cells,44)},{"total_market_cap",field(cells,45)},
            {"limit_up",field(cells,47)},{"limit_down",field(cells,48)},{"volume_ratio",field(cells,49)},
            {"realtime_nav",nullptr},{"float_share",nullptr},{"outer_volume",nullptr},{"inner_volume",nullptr}};
        if (positive(q,"volume") && positive(q,"turnover_rate"))
            q["float_share"]=std::round(q["volume"].get<double>()*100/q["turnover_rate"].get<double>())/100;
        if (!positive(q,"realtime_price")) {
            q["realtime_price"]=nullptr;
            q["risk_warning"]="price_zero";
        } else {
            for (auto limit:{"limit_up","limit_down"})
                if (positive(q,limit) && std::abs(q[limit].get<double>()-q["realtime_price"].get<double>())<.001)
                    q["risk_warning"]=View(limit)=="limit_up"?"涨停标的":"跌停标的";
        }
        try {
            auto observed=quote_time(cells[30]);
            q["timestamp"]=iso_time(observed);
            q["trade_date"]=day_of(observed);
        } catch (const std::exception&) {
            q["timestamp"]=nullptr;
            q["trade_date"]=nullptr;
        }
        bool transaction=traded(q);
        q["is_suspended"]=transaction ? Json(false) : Json(nullptr);
        q["suspension_status"]=transaction?"trading":"unknown";
        rows[code]=std::move(q);
    }
    return rows;
}

QuoteReview review_quotes(const Job& j,const Roster& r,Json raw,Second generated,Second now) {
    QuoteReview out;
    auto& m=out.meta;
    const bool closing=j.slot>=at(15);
    m={{"batch_id",j.batch_id()},{"trade_date",j.day},{"generated_at",iso_time(generated)},
       {"phase",closing?"closing":"intraday"},{"requested",r.all.size()},{"expected",r.active.size()},
       {"received",raw.size()},{"absent_categories",r.absent_categories},{"amount_rule","qt-35-37-v2"}};
    if (j.kind!="realtime" || generated<j.due || generated>=j.deadline || now>=j.deadline ||
        generated>now+30 || now-generated>360 || day_of(now)!=j.day || day_of(generated)!=j.day ||
        !raw.is_object() || r.active.empty() || r.all.empty() || raw.size()>r.all.size() ||
        !std::includes(r.all.begin(),r.all.end(),r.active.begin(),r.active.end())) {
        out.reason="manifest";
        return out;
    }
    std::size_t received=0,valid=0,valid_active=0,traded_active=0,rejected=0;
    Second oldest=generated+31,newest=0;
    for (auto& [code,q]:raw.items()) {
        if (!r.all.contains(code) || !q.is_object() || q.at("code")!=code ||
            q.at("market")!=fund_market(code) || q.at("fetch_source")!="tencent") {
            out.reason="identity";
            return out;
        }
        bool active=r.active.contains(code);
        if (active) ++received;
        auto evidence=trade::inspect(q,true);
        if (q.value("rejected",false) || evidence==trade::Evidence::conflict) {++rejected;continue;}
        if (evidence==trade::Evidence::rounded) {
            q["realtime_amount"]=nullptr;
            q["amount_source"]="qt_37_rounded_zero";
        }
        if (!r.eligible.contains(code) || q.at("trade_date")!=j.day || !q.at("timestamp").is_string()) continue;
        auto stamp=parse_time(q.at("timestamp").get<string>());
        if (!source_ok(stamp,j,generated,now)) continue;
        if (positive(q,"realtime_price")) {
            ++valid;
            valid_active+=active;
            traded_active+=active && trade::priced(evidence);
        }
        q["batch_id"]=j.batch_id();
        oldest=std::min(oldest,stamp);
        newest=std::max(newest,stamp);
        out.quotes[code]=std::move(q);
    }
    m["count"]=out.quotes.size();
    m["received_active"]=received;
    m["rejected"]=rejected;
    m["valid"]=valid;
    m["valid_active"]=valid_active;
    m["tradable_active"]=traded_active;
    if (!out.quotes.empty()) {
        m["oldest_time"]=iso_time(oldest);
        m["source_time"]=iso_time(newest);
    }
    if (raw.size()*2<r.all.size() || !meets95(received,r.active.size())) out.reason="response_coverage";
    else if (!meets95(valid_active,r.active.size())) out.reason="timestamp_or_price";
    else if (closing && !meets95(traded_active,r.active.size())) out.reason="traded_coverage";
    return out;
}

string prior_conflict(const QuoteReview& next,const Json& prior,const Json& m) {
    if (!next.accepted()) return next.reason;
    const auto& n=next.meta;
    if (m.at("trade_date")!=n.at("trade_date") || m.at("generated_at")>=n.at("generated_at") ||
        m.at("requested")>n.at("requested")) return "generation_regression";
    if (m.at("phase")=="closing" && n.at("phase")!="closing") return "phase_regression";
    for (auto& [code,q]:prior.items()) {
        auto point=next.quotes.find(code);
        if (m.at("phase")=="closing") {
            auto old=trade::inspect(q,true);
            if (old!=trade::Evidence::conflict) {
                if (point==next.quotes.end() || (trade::priced(old) && !traded(*point)) ||
                    (positive(q,"realtime_price") && !positive(*point,"realtime_price")))
                    return "closing_loss";
                const auto& before=trade::field(q,"volume");
                const auto& after=trade::field(*point,"volume");
                if ((trade::number(before) && (!trade::number(after) || before>after)) ||
                    amount_regression(q,*point,old)) return "closing_loss";
            }
        }
        if (point!=next.quotes.end() && q.at("timestamp")>point->at("timestamp"))
            return "source_regression";
    }
    return {};
}

Outcome run_realtime(Context& ctx,const Job& j) {
    auto roster=observe(ctx,j);
    if (roster.active.empty() || day_of(ctx.now())!=j.day || ctx.now()>=j.deadline)
        throw FeedError("activity_window");
    Json raw=Json::object();
    ClosingProof originals;
    int failed=0;
    string error;
    for (auto it=roster.all.begin();it!=roster.all.end();) {
        std::set<string> batch;
        string symbols;
        for (int i=0;i<50 && it!=roster.all.end();++i,++it) {
            batch.insert(*it);
            if (i) symbols+=',';
            symbols+=market_symbol(*it);
        }
        try {
            auto data=ctx.fetch(j,Feed::quote,symbols,4500);
            auto captured=ctx.now();
            auto part=qt_rows(data,batch);
            if (j.slot>=at(15)) originals.add(std::move(data),captured,symbols);
            for (auto& [k,q]:part.items()) raw[k]=std::move(q);
        } catch (const FeedError& e) {
            ++failed; error=e.what();
            if (error.starts_with("quote_") || error=="source_paused" || failed>=3) break;
        }
    }
    const auto generated=ctx.now();
    auto out=review_quotes(j,roster,std::move(raw),generated,ctx.now());
    if (error.starts_with("quote_")) out.reason=error;
    out.meta["failed_batches"]=failed;
    out.meta["blocked_sources"]=int(error=="source_paused");
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    auto prior=previous(db,j);
    if (out.accepted() && prior.is_object())
        out.reason=prior_conflict(out,prior.at("quotes"),prior.at("meta"));
    if (!out.accepted()) {
        bool retained=usable_prior(prior,j,roster);
        out.meta["reason"]=out.reason;
        out.meta["published"]=0;
        out.meta["retained"]=retained;
        if (retained) {
            out.meta["retained_source_time"]=prior.at("meta").at("source_time");
            out.meta["retained_batch_id"]=prior.at("meta").at("batch_id");
        }
        writer_fence(db,j.writer_epoch,j.archive_enabled);
        tx.commit();
        return {retained?"retained":"failed",out.meta,error!="source_paused"};
    }
    auto stamp=out.meta.at("generated_at").get<string>();
    auto phase=out.meta.at("phase").get<string>();
    const bool partial=roster.absent_categories || failed || out.meta.at("rejected")!=0;
    const bool limited=phase=="closing" && originals.persist(db,j,out.meta)>0;
    auto quotes=out.quotes.dump(), meta=out.meta.dump();
    Params params={j.day,phase,j.batch_id(),stamp,quotes,meta};
    auto result=db.exec(R"(
        INSERT INTO jkc_ingest_quote(day,phase,batch_id,generated_at,quotes,meta)
        VALUES($1,$2,$3,$4,$5::jsonb,$6::jsonb)
        ON CONFLICT(day,phase) DO UPDATE SET batch_id=excluded.batch_id,
          generated_at=excluded.generated_at,quotes=excluded.quotes,meta=excluded.meta,
          published_at=clock_timestamp()
        WHERE jkc_ingest_quote.generated_at<excluded.generated_at RETURNING batch_id
    )",params);
    auto check=db.exec(R"(
        SELECT FROM jkc_ingest_quote WHERE day=$1 AND phase=$2 AND batch_id=$3 AND generated_at=$4
         AND quotes=$5::jsonb AND meta=$6::jsonb
    )",params);
    if (result.empty() || check.empty() || ctx.now()>=j.deadline)
        throw FeedError("realtime_readback");
    fence(db,j,ctx.now());
    out.meta["published"]=out.quotes.size();
    Outcome outcome{partial || limited?"partial":"complete",std::move(out.meta)};
    // A process may disappear immediately after COMMIT. Do not leave a
    // durable published batch with an unacknowledged running job.
    Queue::finish(db,j,ctx.now(),outcome);
    tx.commit();
    outcome.finalized=true;
    return outcome;
}
} // namespace jkc::ingest
