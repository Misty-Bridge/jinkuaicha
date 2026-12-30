#include "matching.hpp"
#include "table.hpp"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <tuple>

namespace {
using namespace m22;
using std::string;
using std::vector;
using Key=std::tuple<string,string,string>; // date, board, code
using Records=std::map<Key,std::optional<Record>>;
using Dataset=std::map<string,Records>;

bool token(const string& s) {
    return !s.empty() && s.size()<=32 &&
       s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")==s.npos;
}
void valid_key(const Table& r) {
    const auto& d=r("date");
    require(d.size()==8 && digits_only(d) && !d.starts_with("0000"),r.where()+" expected YYYYMMDD");
    const std::chrono::year_month_day ymd{std::chrono::year{integer(d.substr(0,4))},
             std::chrono::month{unsigned(integer(d.substr(4,2)))},std::chrono::day{unsigned(integer(d.substr(6,2)))}};
    require(ymd.ok() && token(r("scope")) && token(r("board")) &&
            digits_only(r("code")) && r("code").size()==6,r.where()+" invalid identity");
}
Dataset load(int argc,char**argv) {
    Dataset data;
    Table t(argv[1]);
    while(t.next()) {
        valid_key(t);
        auto& group=data[t("scope")];
        auto [pos,inserted]=group.try_emplace({t("date"),t("board"),t("code")});
        require(inserted,t.where()+" duplicate identity");
        std::optional<Ratio> nav;
        if(!t("nav").empty()) nav.emplace(t("nav"));
        const unsigned flags=Z*t.b("z")+S0*t.b("s0")+T*t.b("tail");
        pos->second.emplace(Ratio(t("price")),Ratio(t("estimate")),nav,t.i("loss"),flags);
    }
    if(argc==4){
        Table cover(argv[3]);
        std::set<std::tuple<string,string,string>> seen;
        while(cover.next()){
            valid_key(cover);
            const auto& scope=cover("scope");
            auto& group=data[scope];
            const Key key{cover("date"),cover("board"),cover("code")};
            require(seen.emplace(scope,cover("date"),cover("code")).second,"duplicate coverage");
            auto& cell=group[key];
            require(cell.has_value()==bool(cover.b("eligible")),cover.where()+" wrong eligibility");
        }
        std::size_t total=0;
        for(const auto& [scope,g]:data)total+=g.size();
        require(total==seen.size(),"coverage omitted a position");
    }
    for(const auto& [scope,rows]:data){
        std::map<string,string> board;
        for(const auto& [key,rec]:rows){
            const auto& [day,b,code]=key;
            require(board.emplace(code,b).first->second==b,"board change or conflicting identity");
        }
    }
    return data;
}

const std::array<string,6> resolutions{"board","fund","quarter","month","row","date_board"};
string bucket(const Key& key,const string& mode){
    const auto& [d,b,c]=key;
    if(mode=="board")return b;
    if(mode=="fund")return c;
    if(mode=="quarter")return c+"_"+d.substr(0,4)+"Q"+std::to_string(1+(integer(d.substr(4,2))-1)/3);
    if(mode=="month")return c+"_"+d.substr(0,6);
    if(mode=="row")return c+"_"+d;
    return d+"_"+b;
}

void header(std::ostream& o,bool detail) {
    o<<"scope,partition,"<<(detail?"block":"blocks")<<",comparison,opportunities,admitted,verified,"
     <<"a,b,both,known_a_only,known_b_only,missing_a_only,missing_b_only,missing_both,"
     <<"wrong_a,wrong_b,wrong_both,observed,fixed_low,fixed_high,lower_deficit,upper_deficit,"
     <<"known_low,known_high,low,high,quota,observed_pp,fixed_low_pp,fixed_high_pp,low_pp,high_pp";
    if(detail)o<<",lo_a,lo_h,hi_a,hi_h";
    o<<'\n'<<std::fixed<<std::setprecision(9);
}
void write(std::ostream& o,const string& id,Count opportunities,Pair p,const Totals& t,const Solution* cert=nullptr) {
    o<<id<<','<<p.name<<','<<opportunities<<','<<t.admitted<<','<<t.verified<<','
     <<t.a<<','<<t.b<<','<<t.both<<','<<t.known_a_only<<','<<t.known_b_only<<','
     <<t.missing_a_only<<','<<t.missing_b_only<<','<<t.missing_both<<','
     <<t.wrong_a<<','<<t.wrong_b<<','<<t.wrong_both<<','<<t.observed()<<','
     <<t.fixed_low()<<','<<t.fixed_high()<<','<<t.lower_deficit<<','<<t.upper_deficit
     <<','<<t.known_low()<<','<<t.known_high()<<','<<t.low()<<','<<t.high()<<',';
    const auto denom=t.common_quota(p);
    if(denom>0) {
        o<<denom;
        for(auto v:{t.observed(),t.fixed_low(),t.fixed_high(),t.low(),t.high()})
            o<<','<<(100.0L*v/denom);
    }else o<<",,,,,";
    if(cert)o<<','<<cert->lower.a<<','<<cert->lower.h<<','<<cert->upper.a<<','<<cert->upper.h;
    o<<'\n';
}

struct Block {Count size=0;vector<const Record*> members;};
void calculate(const Dataset& data,const fs::path& output) {
    require(fs::create_directory(output),"need a new output directory");
    auto groups=create_output(output/"groups.csv");
    auto total=create_output(output/"summary.csv");
    auto audit=create_output(output/"blocks.csv");
    header(groups,true);header(total,false);
    audit<<"scope,partition,block,opportunities,admitted,verified,positive,actual_ties,duplicate_slots,equal_edges\n";
    for(const auto& [scope,rows]:data){
        using Results=std::array<Totals,comparisons.size()>;
        Results last{},coarse{};
        for(const auto& mode:resolutions){
            std::map<string,Block> blocks;
            for(const auto& [key,r]:rows){
                auto& block=blocks[bucket(key,mode)];
                ++block.size;
                if(r)block.members.push_back(&*r);
            }
            Results combined{};
            for(const auto& [label,b]:blocks){
                const Problem problem(b.members);
                const string id=scope+","+mode+","+label;
                audit<<id<<','<<b.size<<','<<b.members.size()<<','<<problem.slots()<<','
                     <<problem.positive<<','<<problem.actual_ties<<','<<problem.duplicates
                     <<','<<problem.equal_edges<<'\n';
                for(std::size_t j=0;j<comparisons.size();++j){
                    const auto pair=comparisons[j];
                    const auto s=problem.solve(pair);
                    combined[j].add(s.totals);
                    write(groups,id,b.size,pair,s.totals,&s);
                }
            }
            const string id=scope+","+mode+","+std::to_string(blocks.size());
            for(std::size_t j=0;j<comparisons.size();++j){
                const auto& t=combined[j];
                t.check();
                if(mode!="board"){
                    const auto& outer=(mode=="date_board"?coarse:last)[j];
                    require(outer.low()<=t.low()&&t.high()<=outer.high(),"partition containment");
                }
                if(mode=="row") require(t.fixed_low()==t.low()&&t.fixed_high()==t.high(),"singleton mismatch");
                write(total,id,static_cast<Count>(rows.size()),comparisons[j],t);
            }
            if(mode=="board")coarse=combined;
            last=combined;
        }
    }
    groups.close();total.close();audit.close();
}
} // namespace
int main(int argc,char** argv) try {
    require(argc==3 || argc==4,"diagnose22 positions.csv NEW_DIR [coverage.csv]");
    const auto rows=load(argc,argv);
    calculate(rows,argv[2]);
    std::cout<<"scopes "<<rows.size()<<", partitions "<<resolutions.size()<<", comparisons "<<comparisons.size()<<'\n';
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
