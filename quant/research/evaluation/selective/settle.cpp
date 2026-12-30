// V3, step 3. Only after hashing blind decisions. Prices and NAV use original decimal strings.
#include "io.hpp"

namespace replay {
using Key=pair<int,string>;
struct Label {
    string value;
    Clock visible;
};
struct Choice {
    string sign,status;
};
struct Primary {
    int n=0,k0=0,k1=0;
    int out=0,in=0,eo=0,ei=0,ho=0,hi=0;
};
struct ErrorMark {
    int loss=-1;
    Clock visible=0;
};
struct Outcome {
    map<Key,Label> truth;
    map<Key,string> prices;
    map<Key,Choice> chosen;
    map<string,set<int>> events;
    map<Key,ErrorMark> flags;
    map<int,size_t> seq;
    vector<int> grid;
    fs::path dest;
    ofstream output_table;
    Outcome(const fs::path& nav,const fs::path& quotes,const fs::path& dir,
            const fs::path& decisions,const fs::path& conflicts,const fs::path& calendar,int days_lag):
            dest(dir) {
        check(fs::create_directory(dir),"refuse to replace settlement");
        File cal(calendar);
        while(cal.next()) {
            check(size_t(stoi(cal["idx"]))==grid.size(),"calendar index");
            int t=stoi(cal["date"]);
            check(grid.empty()||t>grid.back(),"calendar order");
            seq[t]=grid.size();grid.push_back(t);
        }
        File values(nav),price(quotes),orders(decisions/"choices.csv"),issues(conflicts);
        while(values.next()) {
            Day day=idx::civil_day(values["date"]);
            int d=date(day);string c=values["code"];
            check(truth.emplace(Key{d,c},Label{values["nav"],stamp(day+days(days_lag),80000)}).second,"repeat NAV");
            if(values["event"]!="none")events[c].insert(d);
        }
        while(issues.next())events[issues["code"]].insert(stoi(issues["date"]));
        while(price.next())check(prices.emplace(Key{stoi(price["date"]),price["code"]},price["price"]).second,"repeat price");
        while(orders.next()) {
            Key k{stoi(orders["date"]),orders["code"]};
            check(seq.contains(k.first),"unknown date");
            check(chosen.emplace(k,Choice{orders["sign"],orders["status"]}).second,"duplicate choice");
        }
        output_table=output(dir/"truth.csv");
        output_table<<"date,code,visible,flag,nav,price,sign_true,loss,loss3,classification_bp,log_error,anchor_error,covered,interval_score\n";
    }
    void score(const fs::path& estimates) {
        File est(estimates);
        while(est.next()) {
            auto d=stoi(est["date"]);
            const string& c=est["code"];
            Key k{d,c};
            if(!chosen.contains(k))continue;
            check(flags.emplace(k,ErrorMark{}).second,"duplicate forecast");
            auto& flag=flags.at(k);
            auto& choice=chosen.at(k);
            auto& price=prices.at(k);
            auto label=truth.find(k);
            auto base=stoi(est["base_date"]);
            auto prev=events[c].upper_bound(base?base:d-1);
            bool event=prev!=events[c].end()&&*prev<=d;
            string state=label==truth.end()?"missing":event?"unit":base?"ok":"no_anchor";
            string target=label==truth.end()?"":label->second.value;
            int direction=9,loss3=-1,covered=-1;
            double error=NA,anchor=NA,class_bp=NA,interval_score=NA;
            if(state=="ok") {
                double nav=number(target);
                flag.visible=label->second.visible;
                if(!price.empty()) {
                    direction=rule::sign_decimal(price,target);
                    class_bp=bp(number(price),nav);
                }
                if(pos(est.value("cls"))) {
                    error=bp(est.value("cls"),nav);
                    anchor=bp(est.value("anchor"),nav);
                    if(isfinite(est.value("log_low"))&&isfinite(est.value("log_high"))) {
                        double l=est.value("log_low"),h=est.value("log_high");
                        check(l<=h,"bad interval");
                        covered=(-error>=l&&-error<=h);
                        interval_score=h-l+20*(max(0.,l+error)+max(0.,-error-h));
                    }
                    if(choice.status=="eligible") {
                        auto s=rule::sign_decimal(price,est["cls"]);
                        check(s==stoi(choice.sign)&&direction!=9,"frozen direction");
                        loss3=s!=direction;
                        flag.loss=(s==0||direction==0||s!=direction);
                    }
                } else check(choice.status!="eligible","eligible without point");
            }
            output_table<<d<<','<<c<<','<<flag.visible<<','<<state<<','<<target<<','<<price<<','
                   <<(direction==9?"":to_string(direction))<<','<<flag.loss<<','<<loss3<<','
                   <<class_bp<<','<<error<<','<<anchor<<','<<covered<<','<<interval_score<<'\n';
        }
    }
    void validate(const fs::path& decisions) {
        output_table.close();
        check(flags.size()==chosen.size()&&!flags.empty(),"unsettled rows");
        File rows(decisions/"ranks.csv");
        map<pair<string,int>,Primary> daily;
        set<int> dates;
        set<tuple<string,int,string>> unique;
        while(rows.next()) {
            string scope=rows["scope"];
            int d=stoi(rows["date"]);
            dates.insert(d);
            if(scope!="local"&&scope!="all"&&scope!="verified")continue;
            string c=rows["code"];
            check(unique.emplace(scope,d,c).second,"duplicate rank");
            auto cutoff=Clock(grid.at(seq.at(d)+5))*1000000+150500;
            auto& p=daily[{scope,d}];
            auto& x=flags.at({d,c});
            p.n+=(stoi(rows["n"])>=5 && chosen.at({d,c}).status=="eligible");
            int b=stoi(rows["base"]),v=stoi(rows["bound"]);
            p.k0+=b;p.k1+=v;
            if(b==v)continue;
            bool known=x.loss>=0&&x.visible>0&&x.visible<=cutoff;
            if(b){++p.out;if(known)p.eo+=x.loss;else ++p.ho;}
            else{++p.in;if(known)p.ei+=x.loss;else ++p.hi;}
        }
        check(seq.at(*dates.rbegin())-seq.at(*dates.begin())+1==dates.size(),"calendar gap");
        for(string scope:{"all","local","verified"}) {
            auto fd=output(dest/("clock_"+(scope=="local"?"primary":scope)+".csv"));
            fd<<"date,seq,cutoff,n,k0,k1,out_count,in_count,out_errors,in_errors,out_missing,in_missing,settled\n";
            for(auto d:dates) {
                auto idx=seq.at(d);
                auto& p=daily[{scope,d}];
                check(p.k0==p.k1&&p.out==p.in&&p.k0<=p.n,"matched quotas");
                int cutoff=grid.at(idx+5);
                fd<<d<<','<<idx<<','<<cutoff<<"150500,"<<p.n<<','<<p.k0<<','<<p.k1<<','<<p.out<<','
                  <<p.in<<','<<p.eo<<','<<p.ei<<','<<p.ho<<','<<p.hi<<','<<(cutoff<=*dates.rbegin())<<'\n';
            }
            fd.close();
        }
        cout<<"settled_rows="<<flags.size()<<" calendar="<<dates.size()<<'\n';
    }
};
} // namespace replay
int main(int argc,char** argv) try {
    using namespace replay;
    check(argc>=9,"settle09 NAV QUOTES DEST DECISIONS UNIT_REVIEW CALENDAR DELAY ESTIMATES...");
    int lag=stoi(argv[7]);check(lag>=1&&lag<=5,"delay");
    Outcome result(argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],lag);
    for(int i=8;i<argc;++i)result.score(argv[i]);
    result.validate(argv[4]);return 0;
} catch(const std::exception& e) {
    std::cerr<<"settlement rejected: "<<e.what()<<'\n';return 1;
}
