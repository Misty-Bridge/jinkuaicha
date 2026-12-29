#include "archive_plan.hpp"
#include <algorithm>

namespace jkc::archive {
std::chrono::year_month_day parse_day(const std::string& day) {
    using namespace std::chrono;
    if (day.size()!=10 || day[4]!='-' || day[7]!='-' ||
        day.find_first_not_of("0123456789-")!=std::string::npos ||
        std::count(day.begin(),day.end(),'-')!=2)
        throw std::invalid_argument("invalid trade_date");
    year_month_day value{year{std::stoi(day.substr(0,4))},
                         month{static_cast<unsigned>(std::stoi(day.substr(5,2)))},
                         std::chrono::day{static_cast<unsigned>(std::stoi(day.substr(8)))}};
    if (!value.ok() || int(value.year())<1990) throw std::invalid_argument("invalid trade_date");
    return value;
}

Json preview(Pool& pool,const Json& batch) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    auto p=load_plan(db,batch);
    auto out=p.summary();
    out["preview"]=true;
    out["verified"]=false;
    out["written"]=0;
    tx.commit();
    return out;
}

Json diagnose(Pool& pool,const std::string& day) {
    return preview(pool,{{"trade_date",day},{"batch_id","archive-"+day}});
}

Json apply_checked(Pool& pool,const Json& batch,const std::string& fingerprint) {
    const auto day=batch.at("trade_date").get<std::string>();
    const auto batch_id=batch.at("batch_id").get<std::string>();
    parse_day(day);
    if ((batch.contains("close_bundle") || batch.contains("reviewed_excerpt")) && fingerprint.empty())
        throw std::invalid_argument("offline closing evidence requires reviewed fingerprint");
    const auto request=sha256(batch.dump());
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
    // Transaction-scoped; no session locks remain on a pooled connection.
    if (db.exec("SELECT pg_try_advisory_xact_lock(1246446371,$1::date-date '2000-01-01') AS held",
                {day}).get(0,"held")!="t") throw DbError("55P03");
    if (db.exec("SELECT 1 FROM jkc_archive_authority WHERE singleton AND $1::date BETWEEN first_day AND last_day",
                {day}).empty()) throw std::runtime_error("archive writer disabled");
    auto found=db.exec("SELECT request_hash,receipt FROM jkc_archive_revision WHERE batch_id=$1",{batch_id});
    if (!found.empty()) {
        if (found.get(0,"request_hash")!=request) throw std::invalid_argument("conflicting batch replay");
        auto receipt=found.json(0,"receipt");
        if (!fingerprint.empty() && receipt.at("fingerprint")!=fingerprint)
            throw std::invalid_argument("batch_id already used; choose a new batch");
        receipt["replayed"]=true;
        tx.commit();
        return receipt;
    }
    auto p=load_plan(db,batch);
    if (!fingerprint.empty() && fingerprint!=p.fingerprint)
        throw std::invalid_argument("preview changed; review again");
    auto out=p.summary();
    if (p.writable()) {
        write_verified(db,p);
        out["verified"]=true;
        out["zero_evidence"]=p.proof;
    } else {
        // A failed preflight is evidence, not a publication. Keep all original
        // successes protected through later attempts, even after another failure.
        out["eligible_price"]=p.prices.size();
        out["candidate_missing"]=p.missing;
        out["price_saved"]=0;
        out["saved"]=0;
        out["codes"]=Json::array();
        out["missing_codes"]=p.expected;
        out["zero_codes"]=Json::array();
        out["protected_codes"]=p.previous_saved;
        out["verified"]=false;
    }
    auto row=db.exec(R"SQL(
        INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,evidence_hash,
            state,expected,price_saved,saved,receipt)
        VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10::jsonb)
        RETURNING receipt
    )SQL",{day,std::to_string(p.revision),batch_id,request,p.fingerprint,out.at("state").get<std::string>(),
           out.at("expected").dump(),out.at("price_saved").dump(),out.at("saved").dump(),out.dump()});
    if (row.json(0,"receipt")!=out) throw std::runtime_error("archive receipt mismatch");
    tx.commit();
    return out;
}
Json submit(Pool& pool,const Json& batch) {
    return apply_checked(pool,batch,"");
}
} // namespace jkc::archive
