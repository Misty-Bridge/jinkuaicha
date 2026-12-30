#include "levels.hpp"
#include <algorithm>
#include <set>

namespace idx::delivery {
using namespace std;
using namespace jkc::ingest;
namespace fs=std::filesystem;

static Path event_path(const Path& x,Ms seq){return x/"inbox"/(to_string(seq)+".json");}
static Path record_path(const Path& x,Ms seq){return x/"private/journal"/(to_string(seq)+".json");}
static J bound_years(const Policy& grant,const J& items){
    auto pins=grant.calendar.versions();
    J versions=J::object();
    for(auto& item:items){
        auto y=str(item,"day").substr(0,4);
        versions[y]=pins.at(y);
    }
    return versions;
}

Head Ledger::committed()const{
    const auto path=grant.x/"inbox/head.json";
    require(fs::is_regular_file(path),"awaiting_source");
    J h=parse(read_file(path,4096));
    auto seq=number(h,"sequence");
    string digest_id=str(h,"sha256");
    require(digest(digest_id)&&seq<=1000000000,"bad_head");
    return {seq,digest_id};
}

Ledger::Ledger(const Policy& policy,Clock clock,Ms start)
    :grant(policy),wall(std::move(clock)),started(start){
    folder(grant.x/"inbox");
    folder(grant.x/"private/journal",true);
    head=committed();
    require(sha256(read_file(event_path(grant.x,head.seq),max_batch))==head.sha,"head_digest");
    const auto p=grant.x/"private/state.json";
    if(fs::exists(p)){
        auto saved=parse(read_file(p,4*1024*1024));
        state=std::move(saved.at("state"));
        require(saved.at("sha256")==hash(state)&&state.at("schema")=="ml10.state.v1"&&
                state.at("refs").is_object()&&state.at("series")==policy.series&&
                state.at("grant")==policy.digest_id&&state.at("source")==policy.source,
                "state_binding");
        auto n=number(state,"cursor");
        require(head.seq>=n&&number(state,"checked")<=started,"rollback");
        if(n==head.seq)require(state.at("source_sha256")==head.sha,"sequence_conflict");
        require(state.at("journal")==sha256(read_file(record_path(grant.x,n))),"journal_tail");
    }else{
        state={{"schema","ml10.state.v1"},{"cursor",0},{"checked",0},{"refs",J::object()},
               {"source",grant.source},{"series",grant.series},{"grant",grant.digest_id},
               {"journal",nullptr},{"source_sha256",nullptr}};
    }
}
void Ledger::active(Ms at)const{
    require(at>=started&&at>=state.at("checked").get<Ms>(),"clock_rollback");
    require(head.seq==state.at("cursor").get<Ms>()&&state.at("source_sha256")==head.sha&&
            committed()==head&&sha256(read_file(event_path(grant.x,head.seq),max_batch))==head.sha,
            "retry_sync");
    grant.verify(at);
}

// Immutable accepted wires carry local validation clocks independently of the
// provider clocks. The replaceable state only contains hash-bound references.
Quote Ledger::lookup(const string& key){
    auto& refs=state.at("refs");
    require(refs.contains(key),"missing_level");
    const auto& link=refs.at(key);
    require(link.is_array()&&link.size()==3&&link.at(0).is_number_integer()&&
            link.at(1).is_number_integer(),"invalid_pointer");
    const auto seq=link[0].get<Ms>();
    const auto index=link[1].get<size_t>();
    const auto digest_id=link[2].get<string>();
    require(seq>0&&seq<=state.at("cursor").get<Ms>()&&digest(digest_id),"journal_pointer");
    if(!cache.contains(seq)){
        if(cache.size()>=6)cache.clear();
        auto text=read_file(record_path(grant.x,seq));
        const auto actual=sha256(text);
        require(actual==digest_id,"journal_hash");
        auto entry=parse(text);
        require(entry.at("grant")==grant.digest_id&&entry.at("sequence")==seq,"receipt");
        auto& wire=entry.at("wire").get_ref<const string&>();
        require(entry.at("input_sha256")==sha256(wire),"wire");
        auto event=parse(wire);
        grant.observe(event,seq,number(entry,"observed"));
        require(entry.at("calendar_versions")==bound_years(grant,event.at("items")),"calendar_revision");
        entry["items"]=std::move(event.at("items"));
        entry["digest"]=actual;
        entry.erase("wire");
        cache.emplace(seq,std::move(entry));
    }
    auto& entry=cache.at(seq);
    require(entry.at("digest")==digest_id,"pointer_conflict");
    auto& row=entry.at("items").at(index);
    const auto seen=number(entry,"observed"),checked=number(entry,"checked");
    require(seen<=checked&&checked<=state.at("checked").get<Ms>()&&
            grant.validate(row,seen)==key,"receipt_order");
    return {row,seen,checked,digest_id};
}

static J semantic(J row){
    // Network receipt and validator completion can change on redelivery.
    // Replaying the same source version never changes its unlocked instant.
    row.erase("received_ms");row.erase("validated_ms");
    return row;
}
static bool transition(const J& old,const J& row){
    if(row.at("version")==old.at("version")){
        require(semantic(row)==semantic(old),"content_conflict");
        return false;
    }
    bool newer=row.at("source_ms")>old.at("source_ms");
    require(newer||row.at("source_ms")==old.at("source_ms"),"old_event");
    if(newer){
        require(row.at("evidence")=="intraday"&&!row.contains("supersedes")&&
                !row.value("withdrawn",false),"bad_successor");
    }else{
        require(row.contains("supersedes")&&row.at("supersedes")==old.at("version")&&
                row.at("raw_sha256")!=old.at("raw_sha256"),"unlinked_revision");
        if(old.contains("supersedes"))require(row.at("version")!=old.at("supersedes"),"reused_version");
    }
    require(row.at("first_visible_ms")>old.at("first_visible_ms")&&
            row.at("received_ms")>=old.at("received_ms"),"publication_rollback");
    return true;
}

J Ledger::import(){
    const auto first=state.at("cursor").get<Ms>();
    const auto last=min(head.seq,first+512);
    size_t changed=0,duplicates=0;
    for(Ms seq=first+1;seq<=last;++seq){
        const auto wire=read_file(event_path(grant.x,seq),max_batch);
        const auto input=sha256(wire);
        if(seq==head.seq)require(input==head.sha,"changed_event");
        const auto receipt=record_path(grant.x,seq);
        Ms seen=wall();
        const bool recovery=fs::exists(receipt);
        string record;
        J entry;
        if(recovery){
            record=read_file(receipt);
            entry=parse(record);
            require(entry.at("sequence")==seq&&entry.at("grant")==grant.digest_id&&
                    entry.at("previous")==state.at("journal")&&entry.at("wire")==wire&&
                    entry.at("input_sha256")==input&&number(entry,"checked")<=seen,"recovery_conflict");
            seen=number(entry,"observed");
        }
        require(seen>=state.at("checked").get<Ms>(),"import_rollback");
        auto batch=parse(wire);
        grant.observe(batch,seq,seen);
        auto& items=batch.at("items");
        const auto calendars=bound_years(grant,items);
        if(recovery)require(entry.at("calendar_versions")==calendars,"calendar_revision");
        vector<pair<string,size_t>> move;
        for(size_t n=0;n<items.size();++n){
            auto& item=items[n];
            const auto key=grant.validate(item,seen);
            if(state.at("refs").contains(key)){
                if(!transition(lookup(key).item,item)){++duplicates;continue;}
            }else require(!item.contains("supersedes")&&!item.value("withdrawn",false),"missing_original");
            move.emplace_back(key,n);
        }
        auto checked=recovery?number(entry,"checked"):wall();
        require(checked>=seen,"local_clock");
        if(!recovery){
            J receipt_data={{"sequence",seq},{"grant",grant.digest_id},{"previous",state.at("journal")},
                            {"calendar_versions",calendars},
                            {"wire",wire},{"input_sha256",input},{"observed",seen},{"checked",checked}};
            record=compact(receipt_data);
            save(receipt,record,false);
        }
        const auto receipt_sha=sha256(record);
        for(auto& [key,n]:move)state["refs"][key]=J::array({seq,n,receipt_sha});
        state["cursor"]=seq;state["journal"]=receipt_sha;
        state["checked"]=checked;state["source_sha256"]=input;
        changed+=move.size();
    }
    const auto at=wall();
    require(at>=started&&at>=state.at("checked").get<Ms>(),"clock_rollback");
    grant.verify(at);
    require(committed()==head,"incoming_change");
    if(last!=first){
        // Bound the hot index, not the append-only historical ledger. 620
        // calendar days safely exceed 252 consecutive domestic sessions.
        const auto keep=ymd(at-620LL*86400000);
        auto& refs=state.at("refs");
        for(auto it=refs.begin();it!=refs.end();){
            if(!it.key().starts_with("Q/")&&it.key().substr(0,8)<keep)it=refs.erase(it);
            else ++it;
        }
        string bytes=compact({{"state",state},{"sha256",hash(state)}});
        require(bytes.size()<=4*1024*1024,"hot_index_limit");
        save(grant.x/"private/state.json",bytes,true);
    }
    return {{"schema","ml10.c5.v1"},{"status",last==head.seq?"ready":"catch_up"},{"scope","forward"},
            {"source",grant.source},{"series",grant.series},{"cursor",last},{"target",head.seq},
            {"changed",changed},{"duplicates",duplicates},{"replay",first==last},
            {"journal",state.at("journal")},{"generated_ms",wall()},{"authorized",last==head.seq},
            {"allow_derived_display",last==head.seq&&grant.display}};
}
}
