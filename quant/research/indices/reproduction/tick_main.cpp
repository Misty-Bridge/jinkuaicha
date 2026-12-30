#include "tick.hpp"
#include <iostream>
#include <charconv>

using namespace idx::tick;
static Millis number(std::string_view v) {
    Millis n=0;
    auto [p,ec]=std::from_chars(v.data(),v.data()+v.size(),n);
    if(ec!=std::errc{}||p!=v.data()+v.size()||n<0)throw std::invalid_argument("number");
    return n;
}
int main(int argc,char**argv){
    try{
        Json result;
        if(argc==4&&(std::string_view(argv[1])=="capture"||std::string_view(argv[1])=="capture-close")){
            jkc::ingest::PublicSource src;
            result=capture(argv[2],argv[3],src,now_ms,std::string_view(argv[1])=="capture-close");
        }else if(argc==5&&std::string_view(argv[1])=="read"){
            result=read(argv[2],number(argv[3]),number(argv[4]));
        }else{
            std::cerr<<"index_tick capture|capture-close ROOT ID[,ID...] | read ROOT SEQ DECISION_UTC_MS\n";
            return 2;
        }
        std::cout<<result.dump()<<'\n';
        return result.at("status")=="ok"?0:3;
    }catch(const std::exception& e){
        std::cerr<<"index_tick error "<<e.what()<<'\n';
        return 2;
    }
}
