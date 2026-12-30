// A deterministic transport fixture, unrelated to any real instrument.
// T4 consumes pure internal NAV forecasts. T5 independently projects an
// invented quote. Both consume strictly earlier pairs. The two settlement
// files are written only after the harness has hashed the selected rows.
#include "nav_policy/io.hpp"
#include <openssl/sha.h>
#include <random>

using namespace navtrial;
using namespace std::chrono;
namespace sel=ml08::selective;
namespace {
int date(sys_days t) {
    year_month_day d(t);
    return int(d.year())*10000+unsigned(d.month())*100+unsigned(d.day());
}
I at(int d,int time) { return I(d)*1000000+time; }
std::string digest(const std::string& text) {
    unsigned char result[32];
    SHA256(reinterpret_cast<const unsigned char*>(text.data()),text.size(),result);
    std::ostringstream out;
    for (auto z:result) out<<std::hex<<std::setw(2)<<std::setfill('0')<<int(z);
    return out.str();
}
std::string fixed(double x) {
    std::ostringstream out;
    out<<std::fixed<<std::setprecision(12)<<x;
    return out.str();
}
std::vector<sys_days> calendar(char tag) {
    // Monday-Friday synthetic ticks. These dates are transport keys only.
    auto start=tag=='H'?2024y/January/2:tag=='E'?2021y/January/4:
               tag=='S'?2017y/June/1:2025y/January/2;
    auto prev=sys_days(start)-days(1);
    while (weekday(prev).iso_encoding()>5) prev-=days(1);
    std::vector<sys_days> result{prev};
    for (auto t=sys_days(start);result.size()<200;t+=days(1))
        if (weekday(t).iso_encoding()<=5) result.push_back(t);
    return result;
}
double nav(int code,int d) {
    return 1.+double(((d%10000)*13+code%100*7)%111-55)/10000;
}
double synthetic_quote(int code,int d) {
    if ((code+d)%17==0) return nav(code,d);
    return 1.+double(((d%10000)*3+code%100*17)%321-160)/10000;
}
void blocks(const fs::path& root,const std::vector<sys_days>& grid,char tag) {
    std::map<std::string,int> sizes;
    for (std::size_t i=1;i<grid.size();++i) ++sizes[window(tag,date(grid[i]))];
    for (const auto& [name,n]:sizes) {
        check(!name.empty() && n>=20,"fixture window");
        std::mt19937 rng(20261230);
        auto out=output(root/(name+".blocks"));
        for (int i=0;i<4999;++i) {
            for (int j=0;j<n;j+=20) out<<(j?" ":"")<<std::uniform_int_distribution<int>(0,n-20)(rng);
            out<<'\n';
        }
    }
}
void design(const fs::path& root,char tag,bool cross) {
    auto grid=calendar(tag);
    blocks(root,grid,tag);
    const std::string key=cross?window(tag,date(grid[1])):std::string(1,tag);
    std::ofstream coord,ledger,input,prior;
    if (cross) {
        input=output(root/(key+".input"));
        prior=output(root/(key+".prior"));
        input<<"date,code,board,local,status,quote,release,version,base,known,anchor,cls,lo,hi,n,seq,q1,q0,"
               "price,sign1,m1,z1,actual\n";
        prior<<"code,seq,decision,visible,asof,point,anchor,signed_cls,signed_carry,past_nav\n";
    } else {
        coord=output(root/(key+".calendar"));
        coord<<"date,idx\n";
        for (std::size_t i=0;i<grid.size();++i) coord<<date(grid[i])<<','<<i<<'\n';
        ledger=output(root/(key+".ledger"));
        ledger<<"code,date,nav,event,visible,verified\n";
        input=output(root/(key+".marks"));
        input<<"board,local,code,date,release,version,base_date,base_known,lag,anchor,reason,cls,lo,hi,"
               "q_n,q_last_visible,q_first,q_last,q,qh,mae,log_low,log_high,r_n,median,r,net,net_give\n";
    }
    for (int j=0;j<12;++j) {
        int code=800001+j;
        bool local=j%6<5,board=j>=6;
        Rolling tape(Evidence::scenario);
        std::deque<double> risks;
        double last_point=0,last_anchor=0;
        std::string last_version;
        for (int i=0;i<int(grid.size());++i) {
            auto day=grid[i];
            const int d=date(day);
            auto now=at(d,150500);
            if (!cross) ledger<<code<<','<<d<<','<<nav(code,d)<<",0,"<<at(date(day+days(1)),80000)<<",0\n";
            if (!i) continue;
            auto previous=date(grid[i-1]);
            auto known=at(date(grid[i-1]+days(1)),80000);
            double anchor=nav(code,previous);
            if (i>=2) {
                auto prior_day=at(previous,150500);
                tape.reveal({prior_day,known,last_point,last_anchor,anchor,last_version,Evidence::scenario},now);
                if (cross) prior<<code<<','<<(i-1)<<','<<prior_day<<','<<known<<','<<now<<','<<last_point
                                <<','<<last_anchor<<','<<bps(anchor,last_point)<<','<<bps(last_anchor,anchor)
                                <<','<<anchor<<'\n';
            }
            auto release=at(date(day-days(weekday(day).c_encoding())),180000);
            auto version=digest("fabricated-"+std::to_string(code)+"-"+std::to_string(release));
            auto s=tape.before(now);
            const auto cls_text=fixed(anchor*(1.+double((17*i+9*j)%43-21)/10000));
            const double cls=std::stod(cls_text);
            const double lo=cls*.99996, hi=cls*1.00004;
            if (cross) {
                auto price=(i+j)%37==0 ? fixed(anchor) : fixed(synthetic_quote(code,d));
                auto r=sel::score(cls_text,lo,hi,price,s.q);
                bool eligible=r.status=="ok";
                double z=eligible?r.m/std::max(s.q,1.):missing;
                input<<d<<','<<code<<','<<board<<','<<local<<','<<(eligible?"eligible":"history_short")
                     <<",positive_volume,"<<release<<','<<version<<','<<previous<<','<<known<<','<<fixed(anchor)
                     <<','<<cls_text<<','<<lo<<','<<hi<<','<<s.n<<','<<(i-1)<<','<<s.q<<','<<s.qh<<','
                     <<price<<','<<r.sign<<','<<r.m<<','<<z<<','<<(z>2)<<'\n';
            } else {
                const auto median=sel::median({risks.begin(),risks.end()});
                auto r=sel::nav_score(cls,lo,hi,s.q,s.qh,median);
                input<<board<<','<<local<<','<<code<<','<<d<<','<<release<<','<<version<<','<<previous<<','
                     <<known<<",1,"<<anchor<<",ok,"<<cls_text<<','<<lo<<','<<hi<<','<<s.n<<','<<s.revealed<<','
                     <<s.first<<','<<s.last<<','<<s.q<<','<<s.qh<<','<<s.avg<<','<<s.low<<','<<s.high<<','
                     <<risks.size()<<','<<median<<','<<r.R<<','<<r.status<<','<<r.answer<<'\n';
                if (std::isfinite(r.R)) {
                    risks.push_back(r.R);
                    if (risks.size()>126) risks.pop_front();
                }
            }
            tape.close_day(now,true);
            last_point=cls; last_anchor=anchor; last_version=version;
        }
    }
}
void settle(const fs::path& root,char tag,bool cross) {
    auto key=cross?(tag=='H'?std::string("H24"):std::string("E21")):std::string(1,tag);
    check(fs::exists(root/(cross?"answers.json":"locked-decisions.json")),"selection not locked");
    const auto source=root/(key+(cross?".chosen":".choices"));
    auto dst=output(root/(key+(cross?".target":".outcomes")));
    dst<<(cross?"date,code,state,y\n":"code,date,state,nav\n");
    std::ifstream in(source);
    std::string line;
    check(bool(std::getline(in,line)),"choice header");
    auto grid=calendar(tag);
    std::map<int,int> day_index;
    for (int i=1;i<int(grid.size());++i) day_index[date(grid[i])]=i;
    int rows=0;
    while (std::getline(in,line)) {
        std::istringstream r(line);
        std::string field;
        if (!cross) std::getline(r,field,',');
        std::getline(r,field,','); int d=std::stoi(field);
        std::getline(r,field,','); int c=std::stoi(field);
        auto value=nav(c,d);
        auto i=day_index.at(d);
        std::string state=(c+d)%79==0?"missing":(c+d)%101==0?"unit":"ok";
        if (cross) {
            auto p=(i+c-800001)%37==0 ? nav(c,date(grid[i-1])) : synthetic_quote(c,d);
            int y=state=="ok"?sel::sign_decimal(fixed(p),fixed(value)):9;
            dst<<d<<','<<c<<','<<state<<','<<y<<'\n';
        } else dst<<c<<','<<d<<','<<state<<','<<(state=="ok"?value:missing)<<'\n';
        ++rows;
    }
    check(rows==12*(int(grid.size())-1),"settlement length");
}
}
int main(int argc,char** argv) try {
    check(argc==3,"synthetic_panel design|settle DIRECTORY");
    std::string mode=argv[1];
    bool pre=mode=="design";
    check(pre || mode=="settle","mode");
    for (bool cross : {false,true}) {
        auto root=fs::path(argv[2])/(cross?"cross":"nav");
        if (pre) check(fs::create_directory(root),"new directory required");
        for (char tag : cross?std::string("HE"):std::string("HESD")) {
            if (pre) design(root,tag,cross);
            else settle(root,tag,cross);
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n'; return 1;
}
