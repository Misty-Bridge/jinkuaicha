#include "daily.hpp"
#include <iostream>
int main(int argc,char** argv){
    using namespace idx::delivery;
    try{
        if((argc!=3||std::string_view(argv[1])!="sync")&&
           (argc!=4||(std::string_view(argv[1])!="prepare"&&std::string_view(argv[1])!="history"))){
            std::cerr<<"index-daily sync ROOT | prepare ROOT 1030|1130|1430|1505 | history ROOT YYYYMMDD\n";
            return 2;
        }
        auto out=execute(argv[2],argv[1],argc==4?argv[3]:"",now);
        std::cout<<compact(out);
        return out.at("status")=="ready"?0:3;
    }catch(const Block& e){
        std::cout<<compact(response(e.what()));
        return 3;
    }catch(const std::exception&){
        std::cout<<compact(response("invalid_input_or_io"));return 2;
    }
}
