#include "report.hpp"
using namespace crossed;
void score(Tables& t,const fs::path& root,const std::string& window) {
    Reader decision(root/(window+".chosen"),header);
    Reader labels(root/(window+".target"),"date,code,state,y");
    std::vector<Record> data;
    std::set<int> dates;
    while (decision.next()) {
        auto x=parse(decision);
        check(labels.next() && x.date==labels.num() && x.code==labels.num(),"settlement key");
        x.state=labels.token();
        x.y=labels.num();
        check(x.y==9 || std::abs(x.y)<=1,"invalid outcome");
        if (x.eligible) check((x.state=="ok")== (x.y!=9),"missingness");
        dates.insert(x.date);
        data.push_back(std::move(x));
    }
    check(!labels.next(),"extra targets");
    const Blocks draws(root/(window+".blocks"),int(dates.size()));
    for (int scope=0;scope<2;++scope) {
        const std::string scenario=window+(scope?",C":",B");
        bool diff=false;
        for (const auto& x : data) if (scope || x.local) {
            const auto& z=x.chosen[scope];
            diff|=z.w0!=z.alternate || (x.common() && (x.z0>2)!=(x.z0_alt>2));
            write_coef(t.coefficients,scenario,x,scope);
        }
        for (int reversed=0;reversed<=int(diff);++reversed) {
            for (int board : {-1,0,1}) {
                const auto prefix=scenario+','+std::string(board<0?"ALL":board?"LOF":"ETF")+
                                  (reversed?"_reciprocal":"");
                std::map<int,Calc> dated;
                for (auto d : dates) dated.emplace(d,Calc{});
                Calc total;
                std::map<std::pair<std::string,std::string>,I> reasons;
                for (const auto& x : data) if ((scope || x.local) && (board<0 || x.board==board)) {
                    total.apply(x,scope,reversed);
                    dated.at(x.date).apply(x,scope,reversed);
                    ++reasons[{x.status,x.quote}];
                }
                for (const auto& [key,n] : reasons)
                    t.reason << prefix << ',' << key.first << ',' << key.second << ',' << n << '\n';
                summarize(t,prefix,total,dated,draws);
            }
        }
        std::cout << "PASS " << scenario << " reciprocal decisions differ " << diff << '\n';
    }
}
int main(int argc,char** argv) try {
    check(argc==3,"cross_score DIRECTORY NEW_DESTINATION");
    fs::path root=argv[1],dest=argv[2];
    check(fs::is_regular_file(root/"answers.json") && fs::is_regular_file(root/"outcomes.json"),"locked outcomes");
    check(dest.parent_path()==root && fs::create_directory(dest),"use a new result directory");
    Tables tables(dest);
    for (auto w : {"H24","E21"}) score(tables,root,w);
    tables.close();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAILED " << e.what() << '\n'; return 1;
}
