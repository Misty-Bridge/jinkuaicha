#include "sharp.hpp"
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>

namespace fs=std::filesystem;
using namespace ml08::sharp;
namespace {
using String=std::string;
using Key=std::tuple<int,String,String>;
using detail::require;
using Group=std::pair<String,String>;
constexpr const char* schema="date,board,scope,code,n,k,base,bound,sign,s0,s1,joint,inner_width,loss";
struct Record {
    int code,sign,loss;
    bool base,bound;
    double s0,s1,joint,width;
};
struct Panel {
    int n,k;
    std::vector<Record> records;
};
struct Aggregated {
    int panels=0,n=0,k=0,quota_n=0,unusable_k=0,missing=0,missing_parity=0;
    int bad=0,missing_bound=0,reversed=0,parity=0,forced=0,possible=0;
    int yes=0,no=0,unsure=0,pivots=0;
    Range diff{},tight{},lower_diff{},base{},lower{},must{},may{},count{},conservative{};
    void add(const Aggregated& b){
        panels+=b.panels;n+=b.n;k+=b.k;quota_n+=b.quota_n;unusable_k+=b.unusable_k;
        missing+=b.missing;missing_parity+=b.missing_parity;
        bad+=b.bad;missing_bound+=b.missing_bound;reversed+=b.reversed;parity+=b.parity;
        forced+=b.forced;possible+=b.possible;yes+=b.yes;no+=b.no;unsure+=b.unsure;pivots+=b.pivots;
        auto merge=[](Range& x,Range y){x.low+=y.low;x.high+=y.high;};
        merge(diff,b.diff);merge(tight,b.tight);merge(lower_diff,b.lower_diff);
        merge(base,b.base);merge(lower,b.lower);merge(must,b.must);
        merge(may,b.may);merge(count,b.count);merge(conservative,b.conservative);
    }
    bool valid()const{return k>0&&!unusable_k;}
    String status()const{
        return n==0?"empty":k==0?"no_quota":unusable_k?"unresolved":"numerical";
    }
};
template<class T> T number(const String& s){
    T x{};
    const char* e=s.data()+s.size();
    auto [end,ec]=std::from_chars(s.data(),e,x);
    require(ec==std::errc{}&&end==e&&std::isfinite(x),"number");
    return x;
}
double opt(const String& s){return s=="NA"?std::numeric_limits<double>::quiet_NaN():number<double>(s);}
bool binary(const String& s){require(s=="0"||s=="1","bit");return s=="1";}
int day(const String& s){
    using namespace std::chrono;
    int d=number<int>(s);
    require(s.size()==8&&year_month_day{year(d/10000),month(unsigned(d/100%100)),std::chrono::day(unsigned(d%100))}.ok(),"date");
    return d;
}
std::vector<String> fields(const String& line){
    std::vector<String> out;
    for(size_t i=0;i<=line.size();){
        auto j=line.find(',',i);
        out.push_back(line.substr(i,j-i));
        if(j==String::npos)break;
        i=j+1;
    }
    require(out.size()==14,"columns");
    return out;
}
void validate(const Panel& g){
    const auto& v=g.records;
    require(static_cast<int>(v.size())==g.n&&g.k==(g.n>=5?g.n*80/100:0),"panel count");
    std::vector<int> ids(g.n);std::iota(ids.begin(),ids.end(),0);
    for(bool outer:{false,true}){
        auto score=[&](int i){return outer?v[i].s1:v[i].s0;};
        std::sort(ids.begin(),ids.end(),[&](int i,int j){
            return detail::higher(score(i),v[i].code,score(j),v[j].code);
        });
        for(int j=0;j<g.n;++j){
            const auto& r=v[ids[j]];
            require((outer?r.bound:r.base)==(j<g.k),"selection mismatch");
        }
    }
}
Aggregated analyze(const Panel& g,bool use_joint){
    Aggregated a;
    a.panels=1;a.n=g.n;a.k=g.k;a.quota_n=g.k?g.n:0;
    std::vector<Row> rows;
    for(const auto& r:g.records){
        a.missing+=r.loss<0;a.parity+=r.sign==0;a.missing_parity+=r.loss<0&&r.sign==0;
        double lo=use_joint?r.joint:r.s1,hi=r.s0-r.width;
        if(!std::isfinite(lo)||!std::isfinite(hi)){
            ++a.bad;++a.missing_bound;continue;
        }
        if(r.width<0||lo<r.s1||lo>hi||hi>r.s0||(r.sign==0&&hi>0)){
            ++a.bad;++a.reversed;continue;
        }
        rows.push_back({r.code,lo,hi,r.base,r.sign,r.loss});
        a.yes+=lo>0;a.no+=hi<=0;a.unsure+=lo<=0&&hi>0;
    }
    if(a.bad){
        a.unusable_k=g.k;
        int d=std::min(g.k,g.n-g.k);
        a.conservative={-d,d};
        return a;
    }
    auto result=evaluate(rows,g.k);
    require(result.must_answer==a.yes&&result.may_answer==a.yes+a.unsure,"answer counts");
    a.pivots=result.pivots;
    a.forced=std::accumulate(result.forced.begin(),result.forced.end(),0);
    a.possible=std::accumulate(result.possible.begin(),result.possible.end(),0);
    a.diff=result.difference;a.tight=result.parity_difference;
    a.lower_diff=result.at_lower_difference;a.conservative=result.difference;
    a.base=result.shared_base;a.lower=result.shared_lower;
    a.must=result.shared_must;a.may=result.shared_may;a.count=result.candidate_errors;
    return a;
}

const char* header="date,scope,method,board,status,panels,n,k,quota_n,unresolved_k,missing,missing_parity,parity,"
 "invalid,missing_bounds,invalid_order,must_answer,must_reject,undecided,answer_low,answer_high,can_answer_all,must_answer_all,"
 "pivots,forced,possible,forced_rate,possible_rate,quota_of_all,"
 "base_overlap_low,base_overlap_high,base_share_low,base_share_high,lower_overlap_low,lower_overlap_high,"
 "must_overlap_low,must_overlap_high,may_overlap_low,may_overlap_high,error_low,error_high,"
 "delta_low,delta_high,D_low,D_high,parity_D_low,parity_D_high,lower_D_low,lower_D_high,safe_low,safe_high";
void show(std::ostream& out,int dt,const String& scope,const String& mode,const String& board,const Aggregated& a){
    out<<dt<<','<<scope<<','<<mode<<','<<board<<','<<a.status()<<','<<a.panels<<','<<a.n<<','<<a.k<<','
       <<a.quota_n<<','<<a.unusable_k<<','<<a.missing<<','<<a.missing_parity<<','<<a.parity<<','
       <<a.bad<<','<<a.missing_bound<<','<<a.reversed<<','<<a.yes<<','<<a.no<<','<<a.unsure;
    auto pair=[&](Range v,int n){out<<','<<double(v.low)/n<<','<<double(v.high)/n;};
    auto raw=[&](Range v){out<<','<<v.low<<','<<v.high;};
    if(a.n){
        pair({a.yes,a.n-a.no},a.n);
        out<<','<<(a.no==0)<<','<<(a.yes==a.n);
    }else out<<",NA,NA,NA,NA";
    if(a.valid()){
        out<<','<<a.pivots<<','<<a.forced<<','<<a.possible;
        pair({a.forced,a.possible},a.quota_n);
        out<<','<<double(a.k)/a.quota_n;
        raw(a.base);pair(a.base,a.k);raw(a.lower);raw(a.must);raw(a.may);raw(a.count);
        raw(a.diff);pair(a.diff,a.k);pair(a.tight,a.k);pair(a.lower_diff,a.k);
    }else for(int j=0;j<26;++j)out<<",NA";
    if(a.k)pair(a.conservative,a.k);else out<<",NA,NA";
    out<<'\n';
}

struct Average {
    int calendar=0,eligible=0,settled=0;
    long long n=0,k=0;
    long double x=0,y=0,u=0,v=0,s=0,t=0;
    void add(const Aggregated& a){
        ++calendar;n+=a.n;k+=a.k;
        if(!a.k)return;
        ++eligible;
        s+=static_cast<long double>(a.conservative.low)/a.k;
        t+=static_cast<long double>(a.conservative.high)/a.k;
        if(!a.valid())return;
        ++settled;
        x+=static_cast<long double>(a.diff.low)/a.k;y+=static_cast<long double>(a.diff.high)/a.k;
        u+=static_cast<long double>(a.tight.low)/a.k;v+=static_cast<long double>(a.tight.high)/a.k;
    }
    void report(std::ostream& out,const Group& key)const{
        out<<key.first<<','<<key.second<<','<<calendar<<','<<eligible<<','<<settled<<','<<n<<','<<k;
        if(settled&&settled==eligible)out<<','<<x/settled<<','<<y/settled<<','<<u/settled<<','<<v/settled;
        else out<<",NA,NA,NA,NA";
        if(eligible)out<<','<<s/eligible<<','<<t/eligible;else out<<",NA,NA";
        out<<'\n';
    }
};

std::ifstream input(const fs::path& path){
    std::ifstream f(path);
    String line;
    require(bool(std::getline(f,line)),"input");
    if(line.ends_with('\r'))line.pop_back();
    require(line==schema,"schema");
    return f;
}
std::ofstream file(const fs::path& path){
    std::ofstream f;
    f.exceptions(std::ios::failbit|std::ios::badbit);
    f.open(path);f<<std::setprecision(17);return f;
}
}
int main(int argc,char**argv)try{
    require(argc==3,"ml08_sharp masks.csv new-output-directory");
    auto f=input(argv[1]);
    fs::path out=argv[2];
    require(fs::create_directory(out),"refusing to overwrite");
    auto panels=file(out/"panels.csv"),days=file(out/"daily.csv"),summary=file(out/"summary.csv");
    panels<<header<<'\n';days<<header<<'\n';
    summary<<"scope,method,calendar_days,quota_days,valid_days,n,k,D_low,D_high,parity_D_low,parity_D_high,safe_low,safe_high\n";
    std::map<std::tuple<int,String,String>,Aggregated> totals;
    std::map<Group,Average> means;
    std::set<std::pair<String,int>> codes;
    Key last{};
    Panel g{};
    auto flush=[&](){
        const auto& [date,board,scope]=last;
        validate(g);
        for(bool joint:{false,true}){
            String method=joint?"joint":"original";
            auto a=analyze(g,joint);
            show(panels,date,scope,method,board,a);
            totals[{date,scope,method}].add(a);
        }
    };
    String line;
    while(std::getline(f,line)){
        if(line.ends_with('\r'))line.pop_back();
        const auto r=fields(line);
        const int d=day(r[0]);
        require(!r[1].empty()&&r[1].find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==String::npos,"board");
        require(r[2]=="all"||r[2]=="local","scope");
        Key key{d,r[1],r[2]};
        const int n=number<int>(r[4]),k=number<int>(r[5]);
        require(n>=0&&n<=10000&&k>=0&&k<=n,"panel size");
        if(last!=key){
            require(last<key,"panel order");
            if(std::get<0>(last))flush();
            if(std::get<0>(last)!=d)codes.clear();
            g={n,k,{}};last=key;
        }else require(n>0&&g.n==n&&g.k==k,"panel shape");
        if(!n){
            for(int j=3;j<14;++j)if(j!=4&&j!=5)require(r[j].empty(),"empty panel");
            continue;
        }
        const int code=number<int>(r[3]);
        require(r[3].size()==6&&r[3].find_first_not_of("0123456789")==String::npos&&
                codes.emplace(r[2],code).second,"code");
        Record q{code,number<int>(r[8]),number<int>(r[13]),binary(r[6]),binary(r[7]),
                      number<double>(r[9]),number<double>(r[10]),opt(r[11]),opt(r[12])};
        require(q.sign>=-1&&q.sign<=1&&q.loss>=-1&&q.loss<=1&&q.s1<=q.s0,"label/score");
        require(q.sign!=0||(q.s0<=0&&q.loss!=0),"parity");
        g.records.push_back(q);
    }
    require(f.eof()&&std::get<0>(last)>0,"empty or truncated input");
    flush();
    for(auto& [key,a]:totals){
        const auto& [date,scope,method]=key;
        show(days,date,scope,method,"combined",a);
        means[{scope,method}].add(a);
    }
    for(auto& [group,mean]:means)mean.report(summary,group);
    panels.close();days.close();summary.close();return 0;
}catch(const std::exception&e){std::cerr<<"sharp rejected: "<<e.what()<<'\n';return 1;}
