#include "common.hpp"

int main(int argc,char** argv) try{
    using namespace ext;
    need(argc>=2,"D stage");
    if(string_view(argv[1])=="D-nav"){
        need(argc==7,"D-nav A_DIR B_DIR LABEL_DIR OUTPUT ASOF");
        stage_nav(argv[2],argv[3],argv[4],argv[5],daynum(argv[6]));
    }else{
        need(string_view(argv[1])=="D-dir"&&argc==6,"D-dir C_DIR LABEL_DIR OUTPUT ASOF");
        stage_dir(argv[2],argv[3],argv[4],daynum(argv[5]));
    }
    return 0;
}catch(const std::exception& e){
    std::cerr<<"D rejected: "<<e.what()<<'\n';return 1;
}
