#include "levels.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

namespace idx::delivery {
using namespace std;
using namespace jkc::ingest;

static const set<string> slots={"1030","1130","1430","1505"};
static J envelope(const Ledger& book,Ms stamp,const string& day){
    return {{"schema","ml10.c5.v1"},{"status","ready"},{"scope","forward"},
            {"authorized",true},{"allow_derived_display",book.grant.display},
            {"source",book.grant.source},{"series",book.grant.series},{"ids",book.grant.ids},
            {"day",day},{"sequence",book.head.seq},{"head_sha256",book.head.sha},
            {"grant_sha256",book.grant.digest_id},{"identity_sha256",book.grant.identity},
            {"calendar_versions",book.grant.calendar.versions()},
            {"calendar_approval_sha256",book.grant.calendar.pin_hash()},
            {"generated_ms",stamp}};
}

struct Factor {
    double value{};
    Ms source{},available{},received{},validated{},expires{};
    string version,evidence;
};

// Call only after level() has validated the original decimal text. Distinct
// high-precision source values can round to one long double. Removing only
// insignificant zeroes preserves numerical equality at the wire's scale.
static string decimal_key(string value){
    if(value.find('.')!=string::npos){
        while(value.back()=='0')value.pop_back();
        if(value.back()=='.')value.pop_back();
    }
    value.erase(0,value.find_first_not_of('0'));
    return value;
}

static Factor pair_value(Ledger& book,const string& id,const string& d,const string& prev,
                         bool intra,Ms use_at){
    const string key=base_id(id);
    const auto current=book.lookup((intra?"Q":d)+"/"+key);
    const auto base=book.lookup(prev+"/"+key);
    const J& a=current.item;
    const J& b=base.item;
    require(!a.value("withdrawn",false)&&!b.value("withdrawn",false),"withdrawn");
    require(a.at("day")==d&&b.at("day")==prev&&a.at("basis")==b.at("basis")&&
            a.at("evidence")==(intra?"intraday":"official_final")&&
            b.at("evidence")=="official_final","anchor_day");
    const auto before=level(str(b,"level")),after=level(str(a,"level"));
    if(a.contains("previous_close"))
        require(decimal_key(str(a,"previous_close"))==decimal_key(str(b,"level")),"base_conflict");
    const auto value=double(after/before-1.0L);
    // Match the downstream CLS input contract. A split in units or basis
    // must not silently turn into an admissible return.
    require(isfinite(value)&&abs(value)<0.5,"return_limit");
    const Ms stamp=number(a,"source_ms"),available=max(number(a,"first_visible_ms"),number(b,"first_visible_ms"));
    const Ms received=max(current.observed,base.observed),verified=max(current.checked,base.checked);
    const Ms expires=min({number(a,"expires_ms"),number(b,"expires_ms"),book.grant.expires});
    require(stamp<=available&&available<=received&&received<=verified&&verified<=use_at,"pending");
    require(expires>use_at,"expired");
    const auto version=hash({{"unit","CNY.simple.v1"},{"id",id},{"basis",a.at("basis")},
                             {"current",a.at("version")},{"prior",b.at("version")},
                             {"top",current.receipt},{"base",base.receipt}});
    return {value,stamp,available,received,verified,expires,version,str(a,"evidence")};
}

J Ledger::snapshot(const string& slot){
    require(slots.contains(slot),"slot");
    const auto d=ymd(started);
    require(grant.calendar.open(d),"closed");
    const auto target=1000*quote_time(d+slot+"00");
    require(started<=target,"late");
    require(grant.display,"no_display_rights");
    grant.verify(target);
    active(started);
    const auto previous=grant.calendar.previous(d);
    // The service verifies a two-session calendar footprint for all pools.
    const auto second=grant.calendar.previous(previous);
    J columns=J::array();
    Ms earliest=0,latest=0;
    for(const auto& id:grant.ids){
        const bool lag=id.ends_with(":lag1");
        const bool intraday=!lag&&slot!="1505";
        auto v=pair_value(*this,id,lag?previous:d,lag?second:previous,intraday,target);
        if(!lag){
            if(!earliest||v.source<earliest)earliest=v.source;
            latest=max(latest,v.source);
        }
        if(intraday){
            require(target-v.source<=120000,"stale");
            require((second_of(target/1000)<at(12))==(second_of(v.source/1000)<at(12)),"wrong_session");
            v.expires=min(v.expires,v.source+120001);
        }
        columns.push_back({{"id",id},{"return",v.value},{"version",v.version},{"source_ms",v.source},
                           {"available_ms",v.available},{"received_ms",v.received},
                           {"validated_ms",v.validated},{"expires_ms",v.expires},{"evidence",v.evidence}});
    }
    require(latest>0&&latest-earliest<=60000,"asynchronous");
    J indices={{"previous_session",previous},{"complete",true},{"columns",columns}};
    indices["version"]=hash(indices);
    auto at=wall();active(at);at=wall();
    require(at>=started&&at<=target,"late");
    auto out=envelope(*this,at,d);
    out["slot"]=slot;out["cutoff_ms"]=target;
    out["indices"]=std::move(indices);
    return out;
}

J Ledger::training(const string& end){
    require(end<=ymd(started)&&grant.calendar.open(end)&&1000*quote_time(end+"150000")<=started,"history_day");
    require(grant.display,"no_display_rights");
    active(started);
    J rows=J::array(),omitted=J::array();
    auto d=end;
    Ms valid_until=grant.expires;
    for(size_t i=0;i<252;++i){
        auto p=grant.calendar.previous(d);
        auto s=grant.calendar.previous(p);
        Ms ready=0,row_until=grant.expires;
        J values=J::array(),proofs=J::array();
        try{
            for(auto& id:grant.ids){
                const bool shift=id.ends_with(":lag1");
                auto v=pair_value(*this,id,shift?p:d,shift?s:p,false,started);
                ready=max(ready,v.validated);
                row_until=min(row_until,v.expires);
                values.push_back(v.value);proofs.push_back(v.version);
            }
            rows.push_back({{"end",d+"150000"},{"visible",slot_time(ready)},
                            {"visible_ms",ready},{"version",hash(proofs)},{"x",values}});
            valid_until=min(valid_until,row_until);
        }catch(const Block& e){
            const string msg=e.what();
            if(msg!="missing_level"&&msg!="withdrawn"&&msg!="expired"&&msg!="base_conflict")throw;
            omitted.push_back({{"day",d},{"reason",msg}});
        }
        d=p;
    }
    reverse(rows.begin(),rows.end());
    reverse(omitted.begin(),omitted.end());
    auto checked=wall();active(checked);
    auto generated=wall();
    require(generated>=checked,"clock_rollback");
    auto out=envelope(*this,generated,end);
    out["valid_rows"]=rows.size();
    out["omitted"]=std::move(omitted);
    if(rows.size()<126){
        out["status"]="short_history";out["authorized"]=false;
        out["allow_derived_display"]=false;
        return out;
    }
    require(generated<valid_until,"expired");
    out["expires_ms"]=valid_until;
    out["version"]=hash(rows);
    out["rows"]=std::move(rows);
    return out;
}

static void invalidate(const Path& dir,string_view reason,Ms at){
    J invalid={{"schema","ml10.c5.v1"},{"status",reason},{"authorized",false},
               {"allow_derived_display",false},{"generated_ms",at}};
    auto bytes=compact(invalid);
    for(string name:{"1030","1130","1430","1505","history"}){
        auto target=dir/(name+".json");
        if(filesystem::exists(target))save(target,bytes,true);
    }
}
J execute(const Path& root,const string& op,const string& arg,const Clock& clock){
    folder(root);auto x=root/"indices";folder(x);
    folder(x/"private",true);folder(x/"out",true);
    Lock guard(x/"private/writer.lock");
    const auto begin=clock();
    const bool sync=op=="sync";
    require((sync&&arg.empty())||(op=="prepare"&&slots.contains(arg))||
            (op=="history"&&arg.size()==8&&arg.find_first_not_of("0123456789")==arg.npos),"arguments");
    const auto output=x/"out"/((op=="history"?"history":arg)+".json");
    try{
        Policy policy(root,begin);
        Ledger book(policy,clock,begin);
        if(sync){
            if(book.head.seq!=book.state.at("cursor").get<Ms>())invalidate(x/"out","sync_required",begin);
            return book.import();
        }
        auto out=op=="prepare"?book.snapshot(arg):book.training(arg);
        save(output,compact(out),true);
        auto post=clock();
        book.active(post);
        auto done=clock();
        require(post>=number(out,"generated_ms")&&done>=post,"clock_rollback");
        if(op=="prepare")require(done<=number(out,"cutoff_ms"),"late");
        if(op=="history"&&out.at("status")=="ready")require(done<number(out,"expires_ms"),"expired");
        return out;
    }catch(const exception& e){
        auto code=dynamic_cast<const Block*>(&e)?e.what():"input_or_io";
        auto out=response(code);
        out["generated_ms"]=clock();
        invalidate(x/"out",code,out.at("generated_ms").get<Ms>());
        if(!sync)save(output,compact(out),true);
        return out;
    }
}
}
