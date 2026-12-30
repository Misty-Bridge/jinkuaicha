#include "levels.hpp"

namespace idx::delivery {
using namespace std;
using jkc::ingest::sha256;
namespace fs=std::filesystem;

J deliver(const Path& root,string_view bytes,const Clock& clock){
    require(!bytes.empty()&&bytes.size()<=max_batch,"batch_size");
    folder(root);folder(root/"indices");
    const auto box=root/"indices/inbox";
    folder(box);
    Lock guard(box/"producer.lock");
    const auto start=clock();
    Policy policy(root,start);
    auto batch=parse(bytes);
    const Ms seq=number(batch,"sequence");
    require(seq<=1000000000,"sequence");
    policy.observe(batch,seq,start);
    // Hash the exact upstream wire, not the JSON tree. A retry must deliver
    // the original bytes. A republished record belongs in another sequence.
    const auto payload=sha256(bytes);
    const auto pointer=box/"head.json";
    auto path=[&](Ms n){return box/(to_string(n)+".json");};
    Ms prior=0;
    if(fs::exists(pointer)){
        auto current=parse(read_file(pointer,4096));
        prior=number(current,"sequence");
        require(prior<=1000000000&&str(current,"sha256")==sha256(read_file(path(prior),max_batch)),
                "head_digest");
    }
    require(seq<=prior+1,"sequence_gap");
    const bool replay=seq<=prior;
    const auto event=path(seq);
    if(replay||fs::exists(event)){
        require(read_file(event,max_batch)==bytes,"sequence_conflict");
    }else{
        save(event,bytes,false);
    }
    auto valid=clock();
    require(valid>=start,"clock_rollback");
    policy.verify(valid);
    if(!replay)save(pointer,compact({{"sequence",seq},{"sha256",payload}}),true);
    // The handoff only acknowledges transport. The consumer must separately
    // validate revision ancestry, economic anchors and completeness.
    return {{"schema","ml10.delivery.v1"},{"status","delivered"},{"sequence",seq},{"sha256",payload},
            {"head",replay?prior:seq},{"replay",replay},{"generated_ms",clock()}};
}
}
