#include "jkc/ingest/history.hpp"
#include "jkc/ingest/trade.hpp"
#include "jkc/ingest/realtime.hpp"
#include "../storage/proof.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <tuple>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
using Records=std::map<string,std::map<string,Json>>;
const string& str(const Json& j) {return j.get_ref<const string&>();}
void need(bool value) { if (!value) throw FeedError("evidence_mismatch"); }
bool positive(const Json& n) {return n.is_number() && n>0 && std::isfinite(n.get<double>());}
Json select(const Json& j,std::initializer_list<const char*> fields) {
    Json out=Json::object();
    for (auto f:fields) out[f]=j.at(f);
    return out;
}
Json quote(const Json& j) {
    return select(j,{"code","market","trade_date","batch_id","timestamp","realtime_price","prev_close",
                     "volume","realtime_amount","suspension_status","is_suspended","fetch_source"});
}
string official_source(const string& c) { return fund_market(c)=="SH"?"sse":"szse"; }
string units(View source) {
    if (source=="sse") return "shares/CNY";
    if (source=="szse") return "lots/CNY";
    if (source=="eastmoney") return "lots/CNY/price_milli";
    if (source=="tencent_kline") return "lots/price_CNY";
    throw FeedError("unsupported_evidence_source");
}

Json observation(const string& source,const string& code,const string& at,View bytes,const string& day) {
    auto t=parse_time(at);
    need(day_of(t)==day && second_of(t)>=jkc::ingest::at(15));
    if (source=="tencent_kline") {
        auto v=history_observation(bytes,code,t);
        v["at"]=at;
        return v;
    }
    need(bytes.size()<=256*1024);
    const auto doc=strict_json(bytes);
    Json sample;
    string compact=day;
    std::erase(compact,'-');
    if (source=="sse") {
        sample=select(doc,{"code","date","time","snap"});
        need(fund_market(code)=="SH" && sample["code"]==code &&
             sample["date"].dump()==compact && sample["time"].is_number_integer() &&
             sample["snap"].is_array() && sample["snap"].size()==9 && sample["snap"][0]==code);
        auto observed=quote_time(compact+sample["time"].dump());
        need(second_of(observed)>=jkc::ingest::at(15) && observed<=t+30);
    } else if (source=="szse") {
        need(fund_market(code)=="SZ" && doc.at("code")=="0");
        sample=select(doc,{"code","datetime"});
        auto& d=sample["data"]=select(doc.at("data"),{"code","name","close","open","now",
            "high","low","volume","amount","marketTime"});
        auto stamp=str(d.at("marketTime"));
        need(d["code"]==code && stamp.size()==19 && stamp[10]==' ' && stamp.substr(0,10)==day
            && sample["datetime"]==stamp.substr(0,16));
        stamp[10]='T';
        auto observed=parse_time(stamp+"+08:00");
        need(second_of(observed)>=jkc::ingest::at(15) && observed<=t+30);
    } else if (source=="eastmoney") {
        auto& data=doc.at("data");
        auto& rows=data.at("diff");
        need(fund_market(code)=="SZ" && doc.at("rc").is_number_integer() && doc.at("rc")==0 &&
             rows.is_array() && rows.size()>=2 && rows.size()<=64 && data.at("total")==rows.size());
        std::set<string> seen;
        for (const auto& row:rows) {
            auto c=str(row.at("f12"));
            need(seen.insert(c).second && row.at("f13")==0 && fund_market(c)=="SZ");
            if (c==code) sample=select(row,{"f12","f13","f14","f2","f5","f6","f124","f297"});
        }
        need(sample.is_object() && sample["f297"].dump()==compact && sample["f124"].is_number_integer());
        auto observed=sample.at("f124").get<Second>();
        need(day_of(observed)==day && second_of(observed)>=jkc::ingest::at(15) && observed<=t+30);
    } else throw FeedError("unsupported_evidence_source");
    return {{"sample",std::move(sample)},{"market",fund_market(code)},{"code",code},
        {"unit",units(source)},{"source",source},{"at",at},{"sha256",sha256(bytes)}};
}

bool indication(const Json& q) {
    if (q.at("volume")!=0 || q.at("realtime_amount")!=0 || !positive(q.at("realtime_price")) ||
        q.at("realtime_price")!=q.at("prev_close") || !q.at("is_suspended").is_null() ||
        q.at("suspension_status")!="unknown") return false;
    for (auto k:{"open","high","low","turnover_rate","change_pct"})
        if (q.contains(k) && !q.at(k).is_null() && q.at(k)!=0) return false;
    return true;
}
struct Inputs {
    string day,batch;
    Json bundle;
    std::set<string> targets,recent;
    std::map<string,std::vector<string>> controls;
    Records observations;
    Records extra_by_digest;
    std::set<string> verified;
};

Inputs load(Connection& db,const string& day,bool owned) {
    Inputs in;
    in.day=day;
    auto close=db.exec("SELECT quotes,meta,batch_id FROM jkc_ingest_quote p WHERE day=$1 AND phase='closing'"+
                       (owned?prior_release(true):""),{day});
    if (close.size()!=1) throw FeedError("no_accepted_close");
    in.bundle={{"quotes",close.json(0,"quotes")},{"meta",close.json(0,"meta")}};
    in.batch=close.get(0,"batch_id");
    need(archive::valid_close(in.bundle,day) && in.bundle["meta"]["batch_id"]==in.batch);
    auto dates=db.exec("SELECT trade_date FROM trade_calendar WHERE is_trading AND trade_date<$1 ORDER BY trade_date DESC LIMIT 5",{day});
    need(dates.size()==5);
    for (std::size_t i=0;i<5;++i) in.recent.insert(dates.get(i,"trade_date"));
    auto rows=db.exec(R"(
        WITH recent AS MATERIALIZED (
          SELECT trade_date FROM trade_calendar WHERE trade_date<$1 AND is_trading
          ORDER BY trade_date DESC LIMIT 5
        )
        SELECT r.code,to_jsonb(k) AS daily,
         (SELECT d.close FROM fund_daily d JOIN recent USING(trade_date)
          WHERE d.code=r.code AND )"+dated_trade_sql+R"( ORDER BY trade_date DESC LIMIT 1) prev
        FROM (SELECT DISTINCT code FROM jkc_ingest_roster WHERE day=$1) r
        JOIN fund_info f ON f.code=r.code
        LEFT JOIN jkc_ingest_listing l ON l.code=r.code
        LEFT JOIN fund_daily k ON k.trade_date=$1 AND k.code=r.code
        WHERE f.name ~ '[^[:space:]]' AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
          AND (l.listed_on IS NULL OR l.listed_on<=$1)
    )",{day});
    auto& quotes=in.bundle.at("quotes");
    for (std::size_t i=0;i<rows.size();++i) {
        auto c=rows.get(i,"code");
        if (!quotes.contains(c)) continue;
        const auto& q=quotes.at(c);
        if (!archive::in_close(q,in.bundle.at("meta"),c)) continue;
        if (traded(q) && positive(q.at("realtime_amount")) && positive(q.at("prev_close"))) {
            in.controls[fund_market(c)].push_back(c);
        } else if (indication(q) && zero_shape(rows.json(i,"daily"),day) &&
                   rows.maybe(i,"prev") && decimal(rows.get(i,"prev"))==numeric(q.at("prev_close"))) {
            in.targets.insert(c);
        }
    }
    for (auto& [market,options]:in.controls) {
        std::sort(options.begin(),options.end(),[&](const auto& a,const auto& b) {
            const auto& va=quotes.at(a).at("realtime_amount");
            const auto& vb=quotes.at(b).at("realtime_amount");
            return va==vb?a<b:va>vb;
        });
    }
    auto prev=db.exec("SELECT code,evidence FROM jkc_ingest_zero WHERE day=$1 AND batch_id=$2",{day,in.batch});
    for (std::size_t i=0;i<prev.size();++i) {
        auto code=prev.get(i,"code");
        if (archive::valid_proof(prev.json(i,"evidence"),in.bundle,code) && in.targets.contains(code))
            in.verified.insert(code);
    }
    // Only retain histories for target codes. Previous positive evidence can never
    // be erased by a later response which omits the session.
    auto prior=db.exec(R"(
        SELECT o.code,o.source,o.market,o.unit,o.sample,o.sha256,convert_from(r.body,'UTF8') AS body,
               extract(epoch FROM o.taken_at)::bigint AS captured
          FROM jkc_ingest_observation o
          JOIN jkc_ingest_original r USING(day,source,sha256)
         WHERE o.day=$1 AND o.source_version='public-v1' AND r.source_version=o.source_version
           AND r.captured_at=o.taken_at AND (o.source IN ('szse','sse','eastmoney') OR
             (o.source='tencent_kline' AND o.code IN (SELECT jsonb_array_elements_text($2::jsonb))))
         ORDER BY o.code,o.source,o.taken_at DESC,o.sha256
    )",{day,Json(in.targets).dump()});
    for (std::size_t i=0;i<prior.size();++i) {
        auto c=prior.get(i,"code"), src=prior.get(i,"source");
        auto v=prior.json(i,"sample");
        // Materialized extracts cannot stand in for replayable originals.
        // The separately authorized historical review path is not used here.
        need(v.at("unit")==prior.get(i,"unit") && v.at("market")==prior.get(i,"market")
            && v.at("sha256")==prior.get(i,"sha256") &&
            parse_time(str(v.at("at")))==std::stoll(prior.get(i,"captured"))
            && observation(src,c,str(v.at("at")),prior.get(i,"body"),day)==v);
        if (src=="eastmoney") in.extra_by_digest[str(v.at("sha256"))][c]=v;
        in.observations[c].try_emplace(src,std::move(v));
    }
    auto conflict=db.exec(R"(
        SELECT DISTINCT code FROM jkc_ingest_observation
         WHERE day=$1 AND source IN ('tencent_kline','eastmoney_kline')
           AND (sample->'rows'->-1->>0)=$1::date::text
    )",{day});
    for (std::size_t i=0;i<conflict.size();++i) in.observations[conflict.get(i,"code")]["target_k"]=true;
    return in;
}

bool control_units(const Json& q,const Json& official) {
    auto& sample=official.at("sample");
    bool sh=q.at("market")=="SH";
    auto& volume=sh?sample.at("snap").at(7):sample.at("data").at("volume");
    auto& amount=sh?sample.at("snap").at(8):sample.at("data").at("amount");
    if (!positive(volume) || !positive(amount)) return false;
    // Tencent quotes report whole lots and amounts rounded in ten-thousands of yuan.
    return std::abs(volume.get<double>()/(sh?100:1)-q.at("volume").get<double>())<1 &&
           std::abs(amount.get<double>()-q.at("realtime_amount").get<double>())<=10000;
}

Json candidate(const Inputs& in,const string& c) {
    auto m=fund_market(c),source=official_source(c);
    if (!in.targets.contains(c) || !in.controls.contains(m) || !in.observations.contains(c)) return nullptr;
    const auto& facts=in.observations.at(c);
    if (facts.contains("target_k") || !facts.contains("tencent_kline") || !facts.contains(source)) return nullptr;
    const auto& h=facts.at("tencent_kline");
    if (!in.recent.contains(str(h.at("rows").back().at(0)))) return nullptr;
    const auto& qs=in.bundle.at("quotes");
    auto& official=facts.at(source);
    const bool extra=m=="SZ" && official.at("sample").at("data").at("volume").is_null();
    if (extra && !facts.contains("eastmoney")) return nullptr;
    for (const auto& ref:in.controls.at(m)) {
        if (!in.observations.contains(ref)) continue;
        const auto& options=in.observations.at(ref);
        if (!options.contains(source)) continue;
        string sha=extra ? str(facts.at("eastmoney").at("sha256")) : "";
        if (extra && (!in.extra_by_digest.contains(sha) || !in.extra_by_digest.at(sha).contains(ref))) continue;
        if (!control_units(qs.at(ref),options.at(source))) continue;
        Json proof={{"v",1},{"day",in.day},{"code",c},{"market",m},{"batch_id",in.batch},
            {"quote",quote(qs.at(c))},{"history",h},{"official",official},
            {"extra",extra?facts.at("eastmoney"):Json(nullptr)},
            {"control",{{"code",ref},{"quote",quote(qs.at(ref))},{"official",options.at(source)},
                        {"extra",extra?in.extra_by_digest.at(sha).at(ref):Json(nullptr)}}}};
        if (proof.dump().size()<=8192 && archive::valid_proof(proof,in.bundle,c)) return proof;
    }
    return nullptr;
}
bool persist(Connection& db,const Inputs& in,const string& c,const Json& proof) {
    auto row=db.exec(R"(
        INSERT INTO jkc_ingest_zero(day,code,batch_id,evidence)
        SELECT $1::date,$2::text,$3::text,$4::jsonb WHERE EXISTS(
            SELECT FROM jkc_ingest_quote WHERE day=$1 AND phase='closing' AND batch_id=$3)
        ON CONFLICT(day,code) DO NOTHING
    )",{in.day,c,in.batch,proof.dump()});
    auto saved=db.exec("SELECT evidence FROM jkc_ingest_zero WHERE day=$1 AND code=$2 AND batch_id=$3",
                       {in.day,c,in.batch});
    if (saved.empty() || saved.json(0,"evidence")!=proof) throw FeedError("proof_conflict");
    if (row.affected()==1) signal(db,in.day,c,"verified_zero");
    return row.affected()==1;
}

struct Probe {
    Context& ctx;
    const Job& j;
    Inputs& in;
    int sent=0;
    Second stop;
    std::set<string> blocked;
    bool get(const string& src,const std::vector<string>& codes) {
        if (codes.empty() || blocked.contains(src) || ctx.now()>=stop) return false;
        Feed feed=src=="sse"?Feed::verify_sh:src=="szse"?Feed::verify_sz:Feed::verify_extra;
        if (ctx.source.blocked(feed,ctx.now())) {blocked.insert(src);return false;}
        if (sent) ctx.source.pause(1000);
        if (ctx.now()>=stop || ctx.stopping()) return false;
        {
            auto db=ctx.pool.acquire();
            Transaction tx(db);
            fence(db,j,ctx.now());
            auto allowed=db.exec(R"(
                INSERT INTO jkc_ingest_probe(day,used) VALUES($1,1)
                ON CONFLICT(day) DO UPDATE SET used=jkc_ingest_probe.used+1
                 WHERE jkc_ingest_probe.used<120 RETURNING used
            )",{j.day});
            if (allowed.empty()) {stop=ctx.now();return false;}
            fence(db,j,ctx.now());
            tx.commit();
        }
        ++sent;
        string key;
        for (auto& code:codes) key+=(key.empty()?"":",")+((src=="eastmoney"?"0.":"")+code);
        Records staged;
        string body;
        try {
            body=ctx.fetch(j,feed,key,4000);
            auto captured=iso_time(ctx.now());
            if (src=="eastmoney") need(strict_json(body).at("data").at("total")==codes.size());
            for (auto& c:codes) staged[c][src]=observation(src,c,captured,body,j.day);
        } catch (const std::exception&) {
            blocked.insert(src);
            return false;
        }
        auto db=ctx.pool.acquire();
        Transaction tx(db);
        fence(db,j,ctx.now());
        store_original(db,staged.begin()->second.at(src),body);
        for (auto& [c,records]:staged) store_observation(db,records.at(src));
        fence(db,j,ctx.now());
        tx.commit();
        for (auto& [c,records]:staged) {
            auto& obs=records.at(src);
            if (src=="eastmoney") in.extra_by_digest[str(obs.at("sha256"))][c]=obs;
            in.observations[c][src]=obs;
        }
        return true;
    }
};
} // namespace

bool zero_shape(const Json& daily,const std::string& day) {
    if (daily.is_null()) return true;
    try {
        if (daily.at("trade_date")!=day) return false;
        const auto& state=daily.at("suspension_status");
        for (auto k:{"open","high","low","close","premium_rate","change_pct"})
            if (!daily.at(k).is_null()) return false;
        if (state=="trading") {
            for (auto k:{"volume","amount","turnover_rate","float_share","total_share","data_source","fetch_batch_id"})
                if (!daily.at(k).is_null()) return false;
            return daily.at("nav_source")=="lsjz" && daily.at("nav_type")=="confirmed" &&
                   daily.at("nav_date")==day && positive(daily.at("nav"));
        }
        if (!state.is_null() && state!="unknown") return false;
        for (auto k:{"volume","amount","turnover_rate"})
            if (!daily.at(k).is_null() && daily.at(k)!=0) return false;
        if (daily.at("data_source")=="verified_zero")
            return state=="unknown" && daily.at("volume")==0 && daily.at("amount")==0 &&
                   !trim(str(daily.at("fetch_batch_id"))).empty();
        return daily.at("data_source").is_null() && daily.at("fetch_batch_id").is_null();
    } catch(const std::exception&) {return false;}
}

Outcome run_zero(Context& ctx,const Job& j) {
    if (day_of(ctx.now())!=j.day || second_of(ctx.now())<at(15)) throw FeedError("zero_window");
    Inputs in;
    { auto db=ctx.pool.acquire();in=load(db,j.day,!j.writer_epoch.empty()); }
    Probe probe{ctx,j,in,0,std::min(j.deadline,ctx.now()+145),{}};
    for (string market:{"SH","SZ"}) {
        std::vector<string> targets;
        for (const auto& c:in.targets)
            if (!in.verified.contains(c) && fund_market(c)==market && !in.observations[c].contains("target_k"))
                targets.push_back(c);
        if (targets.empty()) continue;
        auto source=official_source(targets.front());
        string control;
        auto& options=in.controls[market];
        for (std::size_t i=0;i<std::min<std::size_t>(3,options.size());++i) {
            auto& c=options[i];
            if (!in.observations[c].contains(source)) probe.get(source,{c});
            if (in.observations[c].contains(source) &&
                control_units(in.bundle.at("quotes").at(c),in.observations[c].at(source))) {
                control=c;
                break;
            }
        }
        if (control.empty()) continue;
        std::vector<string> extras;
        for (auto& c:targets) {
            if (!in.observations[c].contains(source)) probe.get(source,{c});
            if (market=="SZ" && in.observations[c].contains(source) &&
                in.observations[c].at(source).at("sample").at("data").at("volume").is_null() &&
                !in.observations[c].contains("eastmoney")) extras.push_back(c);
        }
        for (std::size_t i=0;i<extras.size();i+=20) {
            std::vector<string> group{control};
            for (auto n=i;n<std::min(extras.size(),i+20);++n) group.push_back(extras[n]);
            probe.get("eastmoney",group);
        }
    }
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    // Late NAVs or K-lines, a changed close or a new conflict while waiting
    // for exchange responses must be considered before storing any proof.
    auto fresh=load(db,j.day,!j.writer_epoch.empty());
    if (in.batch!=fresh.batch) throw FeedError("close_changed");
    in=std::move(fresh);
    auto verified=in.verified.size();
    int added=0;
    for (const auto& c:in.targets) {
        if (in.verified.contains(c)) continue;
        auto proof=candidate(in,c);
        if (proof.is_null()) {
            auto& facts=in.observations[c];
            auto reason=facts.contains("target_k")?"target_k":
                !facts.contains(official_source(c))?"no_official":
                !facts.contains("tencent_kline")?"no_history":"unverified";
            issue(db,j,c,"zero",reason);
        } else {
            added+=persist(db,in,c,proof);
            ++verified;
            resolved(db,j,c,"zero");
        }
    }
    fence(db,j,ctx.now());
    tx.commit();
    bool full=verified==in.targets.size();
    return {full?"complete":"partial",{{"candidates",in.targets.size()},{"verified",verified},
        {"new",added},{"requests",probe.sent},{"blocked_sources",probe.blocked.size()}},!full};
}

Json verify_import(Pool& pool,const string& day,View input,const std::optional<string>& apply_hash) {
    auto packet=strict_json(input);
    need(iso_day(day) && packet.at("v")==1 && packet.at("day")==day && packet.at("records").is_array()
         && !packet.at("records").empty() && packet.at("records").size()<=240);
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec(apply_hash?"SET TRANSACTION ISOLATION LEVEL SERIALIZABLE":
                       "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY");
    if (apply_hash && db.exec("SELECT FROM jkc_archive_authority WHERE singleton AND "
            "$1::date BETWEEN first_day AND last_day",{day}).empty()) throw FeedError("authority_missing");
    // The separately approved verifier can run on pre-handoff databases.
    // Only an installed handoff has a retirement boundary to enforce.
    const bool switched=apply_hash && db.exec(
        "SELECT to_regclass('public.jkc_ingest_cutover') IS NOT NULL present").get(0,"present")=="t" &&
        !db.exec("SELECT FROM public.jkc_ingest_cutover LIMIT 1").empty();
    if (switched) registered_legacy_check(db);
    const bool owned=switched && !db.exec(
        "SELECT FROM public.jkc_ingest_cutover WHERE cutover_day<=$1",{day}).empty();
    auto in=load(db,day,owned);
    need(in.batch==str(packet.at("batch_id")));
    std::set<std::pair<string,string>> distinct;
    std::vector<Json> observations;
    for (auto& r:packet.at("records")) {
        auto src=str(r.at("source")),code=str(r.at("code"));
        need(distinct.emplace(src,code).second && in.bundle.at("quotes").contains(code)
            && units(src)==str(r.at("unit")) && r.at("market")==fund_market(code)
            && sha256(str(r.at("body")))==str(r.at("sha256")));
        auto v=observation(src,code,str(r.at("at")),str(r.at("body")),day);
        auto& facts=in.observations[code];
        if (facts.contains(src)) need(facts.at(src).at("sha256")==v.at("sha256"));
        if (src=="eastmoney") in.extra_by_digest[str(v.at("sha256"))][code]=v;
        facts[src]=v;
        observations.push_back(std::move(v));
    }
    Json proofs=Json::object();
    for (const auto& c:in.targets) if (!in.verified.contains(c)) {
        auto proof=candidate(in,c);
        if (!proof.is_null()) proofs[c]=std::move(proof);
    }
    auto digest=sha256(string(input)+"\n"+proofs.dump());
    if (apply_hash) {
        need(*apply_hash==digest && !proofs.empty());
        for (std::size_t i=0;i<observations.size();++i) {
            store_original(db,observations[i],str(packet.at("records").at(i).at("body")));
            store_observation(db,observations[i]);
        }
        for (auto& [c,proof]:proofs.items()) persist(db,in,c,proof);
        if (switched) {
            // A SERIALIZABLE snapshot cannot see a post-start legacy signal.
            auto fresh=pool.acquire(std::chrono::milliseconds{150});
            registered_legacy_check(fresh);
        }
    }
    tx.commit();
    return {{"day",day},{"records",observations.size()},{"candidates",in.targets.size()},
        {"verified_prior",in.verified.size()},{"admissible",proofs.size()},
        {"remaining",in.targets.size()-in.verified.size()-proofs.size()},
        {"digest",digest},{"applied",apply_hash.has_value()}};
}
} // namespace jkc::ingest
