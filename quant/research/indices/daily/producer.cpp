#include "daily.hpp"
#include <iostream>
#include <unistd.h>
int main(int argc,char** argv){
    using namespace idx::delivery;
    if(argc!=2||::isatty(STDIN_FILENO)){
        std::cerr<<"index-deliver ROOT expects one approved level batch on stdin\n";
        return 2;
    }
    try{
        std::string wire(max_batch+1,'\0');
        std::cin.read(wire.data(),std::streamsize(wire.size()));
        require(std::cin.eof()&&!std::cin.bad()&&std::cin.gcount()>0&&
                std::size_t(std::cin.gcount())<=max_batch,"batch_size");
        wire.resize(std::size_t(std::cin.gcount()));
        std::cout<<compact(deliver(argv[1],wire,now));
        return 0;
    }catch(const Block& e){
        std::cout<<compact({{"schema","ml10.delivery.v1"},{"status",e.what()}});return 3;
    }catch(const std::exception&){
        std::cerr<<"index-deliver rejected input, policy or I/O\n";return 2;
    }
}
