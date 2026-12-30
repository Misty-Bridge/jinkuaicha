#include "health.hpp"
#include <charconv>
#include <iostream>

static idx::tick::Millis number(std::string_view s){
    idx::tick::Millis value{};
    auto [p,ec]=std::from_chars(s.data(),s.data()+s.size(),value);
    if(ec!=std::errc{}||p!=s.data()+s.size()||value<0)throw std::invalid_argument("number");
    return value;
}

int main(int argc,char**argv)try{
    if(argc!=6){
        std::cerr<<"index_gate ROOT SEQUENCE DECISION_MS intraday|close ID[,ID...]\n";
        return 2;
    }
    auto status=idx::availability::check(argv[1],number(argv[2]),number(argv[3]),argv[4],argv[5]);
    std::cout<<status.dump()<<"\n";
    return status.at("index_ready").get<bool>()?0:3;
}catch(const std::exception&){
    std::cerr<<"index_gate: invalid input or clock\n";return 2;
}
