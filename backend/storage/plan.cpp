#include "archive_plan.hpp"
#include "jkc/price_evidence.hpp"
#include "jkc/dated_trade.hpp"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>

namespace jkc::archive {
namespace {
bool has(Connection& db, const std::string& table) {
    return db.exec("SELECT to_regclass($1) IS NOT NULL AS found", {table}).get(0,"found")=="t";
}
bool code_ok(const std::string& code) {
    return code.size()==6 && code.find_first_not_of("0123456789")==std::string::npos;
}
bool positive(const Json& v) {
    return v.is_number() && v.get<double>()>0 && std::isfinite(v.get<double>());
}
bool null_or_zero(const Json& v) { return v.is_null() || (v.is_number() && v==0); }
bool has_name(const Json& v) {
    return v.is_string() && v.get_ref<const std::string&>().find_first_not_of(" \t\r\n")!=std::string::npos;
}
Codes codes(const Json& array) {
    if (!array.is_array()) throw std::invalid_argument("expected code list");
    Codes result;
    for (const auto& item:array) {
        const auto& code=item.get_ref<const std::string&>();
        if (!code_ok(code) || !result.emplace(code).second)
            throw std::invalid_argument("invalid or duplicate code");
    }
    return result;
}
void retain(Plan& p, const Json& r) {
    const auto saved=codes(r.at("codes"));
    const auto missing=codes(r.at("missing_codes"));
    Codes all=saved;
    all.insert(missing.begin(),missing.end());
    if (all.size()!=saved.size()+missing.size() || r.at("expected")!=all.size() ||
        r.at("saved")!=saved.size() || all.empty())
        throw std::invalid_argument("inconsistent prior receipt");
    if (r.value("trade_date",p.day)!=p.day ||
        (r.contains("expected_codes") && codes(r.at("expected_codes"))!=all))
        throw std::invalid_argument("inconsistent prior identities");
    // Before zero receipts existed every saved member represented a price.
    // Only an explicit, backed zero can be exempted from price retention.
    const auto zeros=r.contains("zero_codes")?codes(r.at("zero_codes")):Codes{};
    if (!std::includes(saved.begin(),saved.end(),zeros.begin(),zeros.end()) ||
        (!zeros.empty() && (!r.contains("price_saved") || !r.contains("zero_evidence"))) ||
        (r.contains("price_saved") && r.at("price_saved").dump()!=std::to_string(saved.size()-zeros.size())))
        throw std::invalid_argument("inconsistent prior prices");
    if (r.contains("zero_evidence")) {
        const auto& proof=r.at("zero_evidence");
        if (!proof.is_object() || proof.size()!=zeros.size())
            throw std::invalid_argument("inconsistent prior zero evidence");
        for (const auto& key:zeros)
            if (!proof.contains(key) || !proof.at(key).is_object() || proof.at(key).empty())
                throw std::invalid_argument("missing prior zero evidence");
    }
    for (const auto& code:saved) if (!zeros.contains(code)) p.previous_prices.insert(code);
    p.prior.insert(all.begin(),all.end());
    p.previous_saved.insert(saved.begin(),saved.end());
    std::size_t count=all.size();
    const auto& excluded=r.at("excluded");
    if (!excluded.is_object()) throw std::invalid_argument("invalid prior exclusions");
    for (auto& [key,reason]:excluded.items()) {
        if (reason.is_array()) {
            auto group=codes(reason);
            count+=group.size();
            all.insert(group.begin(),group.end());
        } else {
            if (!code_ok(key) || !reason.is_string()) throw std::invalid_argument("invalid prior exclusion");
            ++count;
            all.insert(key);
        }
    }
    if (count!=all.size() || r.at("universe")!=count)
        throw std::invalid_argument("prior roster inconsistent");
    p.roster.insert(all.begin(),all.end());
}

void read_prior(Connection& db, Plan& p) {
    const Params day={p.day};
    if (has(db,"archive_daily")) {
        auto row=db.exec("SELECT state,expected,saved,receipt FROM archive_daily WHERE trade_date=$1",day);
        if (!row.empty()) {
            p.legacy["state"]=row.get(0,"state");
            if (p.legacy["state"]=="running" || p.legacy["state"]=="queued")
                p.problem="legacy_writer_active";
            auto receipt=row.json(0,"receipt");
            if (!receipt.is_null()) {
                if (receipt.contains("prior_receipts")) {
                    const auto& history=receipt.at("prior_receipts");
                    if (!history.is_array() || history.size()>2)
                        throw std::invalid_argument("invalid legacy history");
                    for (const auto& past:history) {
                        if (past.contains("prior_receipts"))
                            throw std::invalid_argument("nested legacy history");
                        retain(p,past);
                    }
                }
                retain(p,receipt);
                if (std::to_string(receipt.at("expected").get<int>())!=row.get(0,"expected") ||
                    std::to_string(receipt.at("saved").get<int>())!=row.get(0,"saved"))
                    throw std::invalid_argument("legacy counts inconsistent");
                p.legacy["missing_codes"]=receipt.at("missing_codes");
                p.legacy["pending_info_codes"]=receipt.value("pending_info_codes",Json::array());
                p.legacy["receipt_hash"]=sha256(receipt.dump());
                p.legacy["saved"]=receipt.at("saved");
                p.legacy["expected"]=receipt.at("expected");
            } else if (row.maybe(0,"expected") || row.maybe(0,"saved") || p.legacy["state"]=="complete") {
                p.problem="missing_legacy_receipt";
            }
        }
    }
    if (has(db,"jkc_archive_revision")) {
        // Failed revisions carry protected_codes but old versions did not
        // distinguish prices from zeros there. Replay this day only, using
        // bounded pages of the (trade_date, revision) primary key.
        for (;;) {
            auto rows=db.exec(R"SQL(
                SELECT revision,receipt,batch_id,state,expected,price_saved,saved,evidence_hash
                FROM jkc_archive_revision WHERE trade_date=$1 AND revision>=$2::int
                ORDER BY revision LIMIT 4
            )SQL",{p.day,std::to_string(p.revision)});
            for (std::size_t i=0;i<rows.size();++i) {
                const auto receipt=rows.json(i,"receipt");
                const bool failed=rows.get(i,"state")=="failed";
                if (p.revision==std::numeric_limits<int>::max() ||
                    rows.get(i,"revision")!=std::to_string(p.revision) ||
                    receipt.at("trade_date")!=p.day || receipt.at("batch_id")!=rows.get(i,"batch_id") ||
                    receipt.at("fingerprint")!=rows.get(i,"evidence_hash") ||
                    receipt.at("state")!=rows.get(i,"state") || receipt.at("verified")!=(!failed) ||
                    (failed && rows.get(i,"saved")!="0"))
                    throw std::invalid_argument("inconsistent archive history");
                for (auto field:{"revision","expected","price_saved","saved"})
                    if (receipt.at(field).dump()!=rows.get(i,field))
                        throw std::invalid_argument("inconsistent revision counts");
                if (receipt.at("expected")!=0) retain(p,receipt);
                if (receipt.contains("protected_codes")) {
                    const auto protected_set=codes(receipt.at("protected_codes"));
                    p.previous_saved.insert(protected_set.begin(),protected_set.end());
                }
                p.history_hash=sha256(p.history_hash+receipt.dump());
                ++p.revision;
            }
            if (rows.size()<4) break;
        }
    }
}

Json read_evidence(Connection& db, const Json& batch, Plan& p) {
    const Params day={p.day};
    if (has(db,"jkc_ingest_quote")) {
        auto row=db.exec("SELECT quotes, meta FROM jkc_ingest_quote WHERE day=$1 AND phase='closing'",day);
        if (!row.empty()) p.close={{"quotes",row.json(0,"quotes")},{"meta",row.json(0,"meta")}};
    }
    if (batch.contains("reviewed_excerpt") && (p.close.empty() || batch.contains("close_bundle")))
        throw std::invalid_argument("reviewed excerpts require the accepted database close");
    if (batch.contains("close_bundle")) {
        if (!p.close.empty() && batch.at("close_bundle")!=p.close)
            throw std::invalid_argument("batch conflicts with accepted close");
        p.close=batch.at("close_bundle");
    }
    if (!p.close.empty() && !valid_close(p.close,p.day)) {
        p.problem="invalid_close";
        p.close=Json::object();
    }
    Json proofs=Json::object();
    if (has(db,"job_log")) {
        auto log=db.exec(R"SQL(
            SELECT status,detail FROM job_log WHERE job_name='close_zero_v1'
            AND started_at >= $1::date AND started_at < $1::date+1 ORDER BY id DESC LIMIT 1
        )SQL",day);
        if (!log.empty()) proofs=parse_legacy_evidence(log.maybe(0,"detail").value_or(""),
                                                       log.get(0,"status"),p.day);
    }
    if (has(db,"jkc_ingest_zero")) {
        auto rows=db.exec("SELECT code,evidence FROM jkc_ingest_zero WHERE day=$1",day);
        for (std::size_t i=0;i<rows.size();++i)
            proofs[rows.get(i,"code")]=rows.json(i,"evidence");
    }
    if (batch.contains("reviewed_excerpt")) add_reviewed(db,batch.at("reviewed_excerpt"),p,proofs);
    return proofs;
}

// Existing same-day rows and independently witnessed names cannot vanish if a
// category is removed while the worker is catching up. Listing dates come only
// from a verified exchange notice, never the product's inception date.
Result read_facts(Connection& db, const Plan& p) {
    std::string roster="SELECT code FROM fund_category WHERE category IN ('LOF','ETF')";
    if (has(db,"jkc_ingest_roster"))
        roster+=" UNION SELECT code FROM jkc_ingest_roster WHERE day=$1 AND category IN ('LOF','ETF')";
    std::string listed="NULL::date";
    if (has(db,"jkc_ingest_listing"))
        listed="(SELECT listed_on FROM jkc_ingest_listing l WHERE l.code=r.code "
               "AND listing_source IN ('sse','szse','listing_notice'))";
    const std::string sql=R"SQL(
        WITH roster AS ()SQL"+roster+R"SQL(
            UNION SELECT jsonb_array_elements_text($2::jsonb)
        ), recent AS MATERIALIZED (
            SELECT trade_date FROM trade_calendar WHERE trade_date<$1 AND is_trading
            ORDER BY trade_date DESC LIMIT 5
        ), active AS MATERIALIZED (
            SELECT DISTINCT d.code FROM recent JOIN fund_daily d USING(trade_date)
            WHERE )SQL"+trade::dated_trade_sql+R"SQL(
        )
        SELECT r.code, f.name, f.fund_type, )SQL"+listed+R"SQL( AS listed,
               a.code IS NOT NULL AS active, to_jsonb(d) AS daily, to_jsonb(n) AS latest
        FROM roster r LEFT JOIN fund_info f ON r.code=f.code
          LEFT JOIN active a ON r.code=a.code
          LEFT JOIN fund_daily d ON d.code=r.code AND d.trade_date=$1
          LEFT JOIN LATERAL (
            SELECT nav,nav_date,nav_source FROM fund_daily n
            WHERE n.code=r.code AND n.trade_date<=$1 AND n.nav_date<=n.trade_date
              AND n.nav_type='confirmed' AND n.nav>0 AND n.nav<'Infinity'::numeric
            ORDER BY n.trade_date DESC LIMIT 1
          ) n ON true
        ORDER BY r.code LIMIT 10001
    )SQL";
    return db.exec(sql,{p.day,Json(p.roster).dump()});
}

bool pure_nav(const Json& d) {
    if (d.is_null() || d.at("nav_type")!="confirmed" || d.at("nav_source")!="lsjz" ||
        !positive(d.at("nav")) || d.at("trade_date")!=d.at("nav_date")) return false;
    for (auto k: {"open","high","low","close","volume","amount","turnover_rate","change_pct",
                  "premium_rate","float_share","total_share","fetch_batch_id","data_source"})
        if (!d.at(k).is_null()) return false;
    return true;
}

bool zero_shape(const Json& d) {
    if (d.is_null()) return true;
    const auto& status=d.at("suspension_status");
    if (status=="trading") return pure_nav(d);
    if (!status.is_null() && status!="unknown") return false;
    for (auto k: {"open","high","low","close","premium_rate","change_pct"})
        if (!d.at(k).is_null()) return false;
    for (auto k: {"volume","amount","turnover_rate"})
        if (!null_or_zero(d.at(k))) return false;
    if (d.at("data_source")=="verified_zero")
        return d.at("volume")==0 && d.at("amount")==0 && status=="unknown" && has_name(d.at("fetch_batch_id"));
    return true;
}
bool valid_daily(const Json& d) {
    if (!trade::priced(trade::inspect(d))) return false;
    const auto& source=d.at("data_source");
    return source=="qt_close" || source=="tencent_kline" || source=="eastmoney_kline" || source=="akshare";
}
bool traded_quote(const Json& q) {
    return trade::priced(trade::inspect(q,true)) && trade::field(q,"is_suspended")==false &&
           trade::field(q,"suspension_status")=="trading";
}
bool conflict(const Json& d) {
    if (d.is_null()) return false;
    return d.at("suspension_status")=="suspended" ||
        (!d.at("close").is_null() && !valid_daily(d)) ||
        (!d.at("nav").is_null() && (!positive(d.at("nav")) ||
          d.at("nav_date").is_null() || d.at("nav_date")>d.at("trade_date")));
}

void collect(Plan& p,const Result& result, std::size_t i,const Json& proofs) {
    const auto code=result.get(i,"code");
    if (!code_ok(code) || result.size()>10000) throw std::invalid_argument("invalid roster");
    p.roster.insert(code);
    const auto d=result.json(i,"daily");
    // Fields the archive must never manufacture or overwrite, including on a trigger path.
    Json origin=Json::object();
    if (!d.is_null()) {
        for (auto k: {"fetch_batch_id","open","high","low","turnover_rate","float_share",
                      "total_share","change_pct","data_source","suspension_status","nav","nav_date",
                      "nav_type","nav_source","close","volume","amount","premium_rate"})
            origin[k]=d.at(k);
    }
    p.origin[code]=std::move(origin);
    const auto nav=result.json(i,"latest");
    const auto name=result.maybe(i,"name").value_or("");
    const auto type=result.maybe(i,"fund_type").value_or("");
    const auto listed=result.maybe(i,"listed");
    const bool active=result.get(i,"active")=="t";
    const Json* quote=nullptr;
    if (!p.close.empty() && p.close.at("quotes").contains(code)) {
        const auto& q=p.close.at("quotes").at(code);
        if (in_close(q,p.close.at("meta"),code)) quote=&q;
    }
    const bool daily=valid_daily(d), traded=quote && traded_quote(*quote);
    const bool halt=(quote && quote->contains("is_suspended") && quote->at("is_suspended")==true) ||
        (!d.is_null() && d.at("suspension_status")=="suspended" && d.at("data_source")=="exchange");
    // A malformed target observation cannot disappear through the
    // "inactive" branch or stand in for independently verified zero.
    // A valid dated bar remains authoritative over a damaged quote.
    const bool contradictory=trade::inspect(d)==trade::Evidence::conflict ||
        (!daily && quote && trade::inspect(*quote,true)==trade::Evidence::conflict);
    if (!p.prior.contains(code) && !daily && !traded && !contradictory) {
        std::string why;
        if (listed && *listed>p.day) why="unlisted";
        else if (name.find("货币")!=std::string::npos || type.starts_with("货币")) why="money_market";
        else if (halt) why="suspended";
        else if (!active) why="inactive";
        if (!why.empty()) {
            p.excluded[code]=why;
            return;
        }
    }
    p.expected.insert(code);
    const auto miss=[&](const std::string& why) {
        p.missing.insert(code);
        p.reasons[code]=why;
    };
    if (!has_name(name)) {
        p.pending.insert(code);
        return miss("pending_info");
    }
    if (!d.is_null() && d.at("suspension_status")=="trading" && pure_nav(d)) p.nav_only.insert(code);
    if (contradictory || halt || conflict(d)) return miss("conflict");
    Json item={{"code",code},{"trade_date",p.day},{"fetch_batch_id",p.batch}};
    if (daily || traded) {
        if (daily) {
            for (auto k: {"open","high","low","close","volume","amount","turnover_rate","float_share",
                          "change_pct","data_source","suspension_status"}) item[k]=d.at(k);
        } else {
            item["close"]=quote->at("realtime_price");
            // PG's BIGINT JSON input rejects "3.0" despite being integral.
            // inspect() has checked the range and exact integer value.
            item["volume"]=quote->at("volume").get<std::int64_t>();
            item["data_source"]="qt_close";
            item["suspension_status"]="trading";
            if (quote->contains("realtime_amount") && positive(quote->at("realtime_amount")))
                item["amount"]=quote->at("realtime_amount");
            // Existing OHLC values survive the upsert. Check this combined
            // row as well as the incoming quote before counting the price.
            if (!d.is_null()) {
                auto merged=item;
                for (auto k:{"open","high","low"}) merged[k]=d.at(k);
                if (!valid_daily(merged)) return miss("conflict");
            }
        }
        p.prices.insert(code);
    } else {
        if (!zero_shape(d)) return miss("conflict");
        if (!proofs.contains(code)) return miss(quote?"no_proof":"no_close");
        if (!quote || !valid_proof(proofs.at(code),p.close,code)) return miss("invalid_proof");
        item.update({{"data_source","verified_zero"},{"suspension_status","unknown"},
                     {"volume",0},{"amount",0},{"close",nullptr}});
        p.zeros.insert(code);
        p.proof[code]=proofs.at(code);
    }
    if (!nav.is_null()) item.update(nav);
    p.records.push_back(std::move(item));
}

void check_declarations(const Json& batch, const Plan& p) {
    for (const auto& [key,set]:std::initializer_list<std::pair<const char*,const Codes*>>{
            {"expected",&p.expected},{"roster",&p.roster},{"pending_info",&p.pending},{"missing_codes",&p.missing}}) {
        if (batch.contains(key) && codes(batch.at(key))!=*set)
            throw std::invalid_argument("declared roster differs from database");
    }
    if (batch.contains("excluded") && batch.at("excluded")!=p.excluded)
        throw std::invalid_argument("exclusion mismatch");
    if (batch.contains("zero_evidence") && batch.at("zero_evidence")!=p.proof)
        throw std::invalid_argument("zero evidence mismatch");
    if (batch.contains("rows")) {
        const auto& rows=batch.at("rows");
        if (!rows.is_array() || rows!=p.records) throw std::invalid_argument("unverified rows");
    }
}
} // namespace

Plan load_plan(Connection& db, const Json& batch) {
    Plan p;
    p.day=batch.at("trade_date").get<std::string>();
    p.batch=batch.at("batch_id").get<std::string>();
    parse_day(p.day);
    if (p.batch.empty() || p.batch.size()>36 || p.batch.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-.:")!=std::string::npos)
        throw std::invalid_argument("invalid batch_id");
    auto cal=db.exec(R"SQL(
        SELECT (EXISTS (SELECT 1 FROM trade_calendar WHERE trade_date=$1 AND is_trading)
            AND $1::date<current_date AND
            (SELECT count(*) FROM (SELECT 1 FROM trade_calendar WHERE is_trading AND trade_date<$1 LIMIT 5) dates)=5) AS valid
    )SQL",{p.day});
    if (cal.get(0,"valid")!="t") throw std::invalid_argument("not a past trading day or calendar incomplete");
    read_prior(db,p);
    const auto proofs=read_evidence(db,batch,p);
    auto facts=read_facts(db,p);
    for (std::size_t i=0;i<facts.size();++i) collect(p,facts,i,proofs);
    if (!p.reviewed.empty()) {
        for (auto& [code,outcome]:p.reviewed.at("outcomes").items()) {
            if (outcome!="evidence_verified") continue;
            if (p.prices.contains(code)) outcome="existing_trade";
            else if (p.zeros.contains(code)) outcome="eligible_zero";
            else if (p.reasons.contains(code)) outcome="ineligible_"+p.reasons.at(code).get<std::string>();
            else outcome="outside_denominator";
        }
    }
    if (p.expected.empty()) p.problem="empty_roster";
    else if (p.prices.size()*100<p.expected.size()*95) p.problem="price_coverage";
    for (const auto& code:p.previous_saved)
        if (!p.prices.contains(code) && !p.zeros.contains(code)) p.problem="prior_record_lost";
    for (const auto& code:p.previous_prices)
        if (p.zeros.contains(code)) {
            p.problem="prior_price_lost";
            p.reasons[code]=p.problem;
        }
    check_declarations(batch,p);
    p.fingerprint=sha256(Json::array({p.day,p.batch,p.revision,p.records,p.origin,p.proof,p.reasons,p.excluded,
                                     p.legacy,p.reviewed,p.history_hash,p.close}).dump());
    return p;
}

bool Plan::writable() const { return problem.empty(); }
Json Plan::summary() const {
    Codes stored=prices;
    stored.insert(zeros.begin(),zeros.end());
    const auto state=!writable()?"failed":missing.empty()?"complete":"partial";
    return {{"trade_date",day},{"batch_id",batch},{"revision",revision},{"state",state},
            {"universe",roster.size()},{"expected",expected.size()},{"expected_codes",expected},
            {"saved",stored.size()},{"price_saved",prices.size()},{"zero_codes",zeros},{"codes",stored},
            {"missing_codes",missing},{"pending_info",pending},{"reasons",reasons},{"excluded",excluded},
            {"legacy",legacy},{"reviewed_excerpt",reviewed},{"pure_nav_trading",nav_only},{"reason",writable() && !missing.empty()?"missing_active":problem},
            {"fingerprint",fingerprint}};
}
} // namespace jkc::archive
