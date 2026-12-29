#include "internal.hpp"
#include "migration.hpp"
#include <openssl/crypto.h>
#include <array>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace jkc;
using namespace jkc::identity;
Json receive_projection() {
    struct stat file{};
    require(!fstat(STDIN_FILENO,&file) && (S_ISFIFO(file.st_mode) || S_ISSOCK(file.st_mode)));
    std::array<char,16384> buf{};
    std::string input;
    constexpr size_t cap=12*1024*1024;
    while(std::cin) {
        std::cin.read(buf.data(),buf.size());
        auto n=static_cast<size_t>(std::cin.gcount());
        require(input.size()+n<=cap);
        input.append(buf.data(),n);
    }
    require(std::cin.eof() && !input.empty());
    auto parsed=parse_json(input,cap,18);
    OPENSSL_cleanse(buf.data(),buf.size());
    OPENSSL_cleanse(input.data(),input.size());
    return parsed;
}
void socket_only() {
    const char* host=std::getenv("PGHOST");
    require(host && *host=='/' && std::string_view(host).find(',')==std::string_view::npos);
    struct stat st{};
    require(lstat(host,&st)==0 && S_ISDIR(st.st_mode) && !(st.st_mode&0027));
    for(const auto* k:{"PGHOSTADDR","PGSERVICE","PGPASSWORD","PGOPTIONS","PGSERVICEFILE","PGPASSFILE"})
        require(!std::getenv(k));
    for(const auto* k:{"PGUSER","PGDATABASE"}) {
        const auto* value=std::getenv(k);
        require(value && *value && std::string_view(value).find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789-")==std::string_view::npos);
    }
    require(setenv("PGPASSFILE","/dev/null",1)==0);
}
} // namespace

int main(int argc,char** argv) {
    try {
        using namespace jkc::identity;
        rlimit none{0,0};
        require(!setrlimit(RLIMIT_CORE,&none) && !prctl(PR_SET_DUMPABLE,0) && geteuid()!=0);
        require(argc==2 || argc==6);
        auto op=std::string_view(argv[1]);
        ImportMode mode=ImportMode::check;
        std::string_view totals;
        unsigned generation=0;
        if(op=="--check")require(argc==2);
        else {
            require(argc==6 && (op=="--apply" || op=="--seal") && std::string_view(argv[2])=="--expect" &&
              std::string_view(argv[4])=="--generation");
            mode=op=="--apply"?ImportMode::apply:ImportMode::seal;
            totals=argv[3];
            std::string_view input=argv[5];
            auto [end,ec]=std::from_chars(input.data(),input.data()+input.size(),generation);
            require(ec==std::errc{} && end==input.data()+input.size());
        }
        socket_only();
        auto payload=receive_projection();
        jkc::Pool pool("",1);
        auto out=stage(pool,std::move(payload),mode,totals,generation);
        std::cout<<out.dump()<<'\n';
        return 0;
    } catch(const jkc::DbError& e) {
        std::cerr<<"identity staging database refusal ("<<e.sqlstate()<<")\n";
    } catch(...) {
        std::cerr<<"identity staging refused\n";
    }
    return 2;
}
