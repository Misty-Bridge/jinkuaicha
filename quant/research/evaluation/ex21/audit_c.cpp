#include "common.hpp"

int main(int argc,char** argv) try{
    using namespace ext;
    need(argc==6,"audit_c A_DIR B_DIR MEMBERS.CSV QUOTES.CSV OUTPUT");
    stage_c(argv[1],argv[2],argv[3],argv[4],argv[5]);
    return 0;
}catch(const std::exception& e){
    std::cerr<<"C rejected: "<<e.what()<<'\n';return 1;
}
