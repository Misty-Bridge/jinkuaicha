// Four separately witnessed exchange lists. Candidate only; never mutates a production list.
#include "../receipt.hpp"
#include <array>
#include <cstdint>
#include <limits>

namespace {
using namespace receipts;
using U=std::uint64_t;
struct Listing {
    string code,board,market;
    U quantity;
};
struct Amount {
    string code,market;
    U nominal,low,high;
    bool corroborated=false;
};
constexpr size_t per_board=100;
constexpr size_t margin=5;

U product(U a,U b) {
    need(a>0&&b>0&&a<=std::numeric_limits<U>::max()/b);
    return a*b;
}
U nav(const J& x) {
    auto s=str(x,"nav");
    auto dot=s.find('.');
    need(dot!=string::npos&&dot>0&&dot<=6&&s.size()>dot+1&&s.size()<=dot+5);
    need(dot==1||s[0]!='0');
    need(s.find_first_not_of("0123456789.")==string::npos&&s.find_last_of('.')==dot);
    s.erase(dot,1);s.append(dot+4-s.size(),'0');
    U amount=0;
    auto r=from_chars(s.data(),s.data()+s.size(),amount);
    need(r.ec==errc{}&&r.ptr==s.data()+s.size()&&amount>0);
    return amount;
}
void witness(const J& v,const string& d,I until) {
    receipts::hash(str(v,"source_version"));
    auto at=number(v,"received_ms");
    need(at<=until&&bj(at)>=receipts::day(d));
}
using Pool=map<string,Listing>;
Pool lists(const J& groups,const string& d,I until) {
    need(groups.is_array()&&groups.size()==4);
    set<string> segments;
    Pool result;
    for(const auto& g:groups){
        keys(g,{"day","board","market","unit","source_version","received_ms","reported_count","rows"});
        const string b=str(g,"board"),m=str(g,"market");
        need((b=="ETF"||b=="LOF")&&(m=="sh"||m=="sz")&&segments.insert(b+m).second);
        need(str(g,"day")==d&&str(g,"unit")=="listed_shares");
        witness(g,d,until);
        const auto& rows=g.at("rows");
        need(rows.is_array()&&rows.size()==static_cast<size_t>(number(g,"reported_count")));
        for(auto&r:rows){
            keys(r,{"code","shares"});
            auto c=str(r,"code");
            need(valid(c)&&c.front()==(m=="sh"?'5':'1'));
            U qty=number(r,"shares");
            need(qty<=10000000000000ULL);
            need(result.emplace(c,Listing{c,b,m,qty}).second);
        }
    }
    return result;
}
void check_nav(const J& q,const string& code,const string& d,I until) {
    keys(q,{"day","class_code","nav","unit","source_version","received_ms"});
    need(str(q,"day")==d&&str(q,"class_code")==code&&str(q,"unit")=="CNY_per_share");
    witness(q,d,until);
}
J evaluate(const J& in,const string& input_hash) {
    keys(in,{"schema","valuation_day","roster_day","known_by_ms","as_at","current","values","exceptions","cross","reports"});
    need(str(in,"schema")=="fund.census.v1");
    const string date=str(in,"valuation_day"),active=str(in,"roster_day");
    const auto dt=receipts::day(date),rt=receipts::day(active);
    const auto until=number(in,"known_by_ms");
    // This is an audit of received snapshots, not an assertion of their historical public time.
    need(dt<=rt&&rt<=bj(until)&&until<=now()&&scheduled(dt)==true&&scheduled(rt)==true);
    const auto base=lists(in.at("as_at"),date,until),live=lists(in.at("current"),active,until);
    auto& values=in.at("values");auto& excluded=in.at("exceptions");
    auto& cross=in.at("cross");auto& reports=in.at("reports");
    for(auto* table:{&values,&excluded,&cross,&reports}){
        need(table->is_object());
        for(const auto&[c,v]:table->items())need(base.contains(c));
    }
    for(const auto&[code,v]:values.items()){check_nav(v,code,date,until);nav(v);}
    for(const auto&[code,v]:cross.items()){check_nav(v,code,date,until);nav(v);}
    for(const auto&[code,v]:reports.items()){
        keys(v,{"day","class_code","reported_on","source_version","received_ms"});
        need(str(v,"day")==date&&str(v,"class_code")==code);
        auto report_day=str(v,"reported_on");need(receipts::day(report_day)>dt);
        witness(v,report_day,until);
    }
    map<string,vector<Amount>> ranked;
    J newer=J::array(),absent=J::array(),unexplained=J::array(),boards=J::object();
    map<string,vector<string>> unresolved;
    for(auto&[c,t]:live)if(!base.contains(c))newer.push_back(c);
    for(auto&[c,t]:base){
        if(live.contains(c))need(live.at(c).market==t.market&&live.at(c).board==t.board);
        if(excluded.contains(c)){
            const auto& v=excluded.at(c);
            keys(v,{"kind","effective_day","source_version","received_ms"});
            auto why=str(v,"kind");
            need(why=="money"||why=="ceased"||why=="delisted");
            auto eff=str(v,"effective_day");
            need(receipts::day(eff)<=rt);
            if(why!="delisted")need(receipts::day(eff)<=dt);
            else need(!live.contains(c));
            witness(v,eff,until);
        }
        if(!live.contains(c)){
            absent.push_back(c);
            if(!excluded.contains(c))unexplained.push_back(c);
            continue;
        }
        if(excluded.contains(c))continue;
        if(!values.contains(c)){unresolved[t.board].push_back(c);continue;}
        const auto& v=values.at(c);
        U p=nav(v),q=t.quantity;
        const U spread=t.market=="sh"?50:0;
        need(q>spread);
        // Nominal units = 0.0001 CNY; bounds = 0.00001 CNY. Use no binary floating point.
        // The bounds condition on +/- 50 listed shares (SH only) and +/- 0.00005 CNY NAV.
        bool corroborated=cross.contains(c)&&reports.contains(c)&&
                          nav(cross.at(c))==p&&str(cross.at(c),"source_version")!=str(v,"source_version");
        ranked[t.board].push_back({c,t.market,product(q,p),product(q-spread,p*10-5),
                                   product(q+spread,p*10+5),corroborated});
    }
    string roster;
    bool stable=unexplained.empty();
    for(const string b:{"ETF","LOF"}){
        auto& rows=ranked[b];
        sort(rows.begin(),rows.end(),[](auto&a,auto&b){
            return a.nominal==b.nominal?a.code<b.code:a.nominal>b.nominal;
        });
        auto& board=boards[b];
        const auto n=rows.size(),u=unresolved[b].size();
        vector<string> missing_checks;
        J selected=J::array(),ordered=J::array();
        U low=std::numeric_limits<U>::max(),high=0;
        for(size_t i=0;i<n;++i){
            auto& f=rows[i];
            if(i<per_board){
                roster+=f.code+"\r\n";selected.push_back(f.code);low=min(low,f.low);
            }else high=max(high,f.high);
            if(i<per_board+margin&&!f.corroborated)missing_checks.push_back(f.code);
            if(i<per_board+margin){
                size_t best=1,worst=1+u;
                for(auto&o:rows)if(o.code!=f.code){
                    if(o.low>f.high||(o.low==f.high&&o.code<f.code))++best;
                    if(o.high>f.low||(o.high==f.low&&o.code<f.code))++worst;
                }
                ordered.push_back({{"code",f.code},{"rank",i+1},{"market",f.market},
                    {"listed_nav_1e4",f.nominal},{"low_1e5",f.low},{"high_1e5",f.high},
                    {"best_rank",best},{"worst_rank",worst},{"corroborated",f.corroborated}});
            }
        }
        bool stable_here=n>=per_board&&u==0&&missing_checks.empty()&&low>high;
        board={{"signed_off",false},{"eligible_count",n},{"provisional_count",selected.size()},
               {"unresolved_active_codes",unresolved[b]},{"missing_crosschecks",missing_checks},
               {"conditional_boundary_separated",n>=per_board&&u==0&&low>high},
               {"size_review_passed",stable_here},{"top_and_margin",ordered}};
        if(n>=per_board){
            board["inside_min_1e5"]=low;board["outside_max_1e5"]=high;
        }
        if(stable_here)board["codes"]=selected;
        stable=stable&&stable_here;
    }
    J out={{"schema","fund.census.audit.v1"},{"scope","candidate_only"},{"authorized",false},{"pit",false},
           {"input_sha256",input_hash},{"valuation_day",date},{"roster_day",active},{"known_by_ms",until},
           {"initial_count",base.size()},{"current_count",live.size()},{"outside_base",newer},
           {"not_in_current",absent},{"absence_without_evidence",unexplained},{"boards",boards},{"size_review_passed",stable}};
    if(stable)out["roster_sha256"]=digest(roster);
    out["version"]=digest(out.dump());
    return out;
}
}
int main(int argc,char**argv)try{
    need(argc==3);string pin=argv[2];receipts::hash(pin);
    auto b=bytes(argv[1]);need(digest(b)==pin);
    auto result=evaluate(parse(b),pin);
    cout<<result.dump()<<'\n';
    return result.at("size_review_passed")==true?0:3;
}catch(...){cerr<<"fund-census: missing proof or invalid cross-section\n";return 2;}
