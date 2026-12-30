// Independent input bridge for the shared 08 calibration arithmetic.
#include "io.hpp"
int main(int argc,char** argv) try {
    using namespace replay;
    check(argc==4,"check08 ERRORS CHECKPOINTS OUTPUT");
    File errors(argv[1]),queries(argv[2]);
    auto out=output(argv[3]);
    map<string,vector<rule::Residual>> data;
    while(errors.next()){
        data[errors["code"]].push_back({stoll(errors["decision"]),stoll(errors["visible"]),
               errors.value("signed_bp"),errors.value("anchor_bp"),errors["version"]});
    }
    out<<"id,status,n,q,qh,mae,l,h,sign,base,answer\n";
    while(queries.next()){
        auto h=rule::calibrate_log(data.at(queries["code"]),stoll(queries["asof"]));
        auto sign=queries["price"].empty()?"":to_string(rule::sign_decimal(queries["price"],queries["cls"]));
        auto z=rule::score(queries["cls"],queries.value("lo"),queries.value("hi"),queries["price"],h.q);
        out<<queries["id"]<<','<<h.status<<','<<h.n<<','<<h.q<<','<<h.qH<<','<<h.mean_absolute
           <<','<<h.p05<<','<<h.p95<<','<<sign<<','<<z.base<<','<<z.answer<<'\n';
    }
    out.close();return 0;
} catch(const std::exception& e){
    std::cerr<<"fixture rejected: "<<e.what()<<'\n';return 1;
}
