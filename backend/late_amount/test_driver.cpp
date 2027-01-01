// QA only. Use a private PG14 cluster in the offline test sandbox.
#include "late.hpp"
#include <iostream>
#include <cstdlib>
using namespace jkc;
int main(){
    try{
        auto socket=std::getenv("PGHOST");
        if(!socket||!std::string(socket).starts_with("/tmp/jkc-qa-")||
           std::string(socket).find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz/_-")!=std::string::npos)return 2;
        Json j;std::cin>>j;
        std::string op=j.at("op"),d=j.at("day"),c=j.at("code");
        auto role=j.value("test_role",std::string(op=="add"?"qa_writer":op=="freeze"?"qa_lock":"qa_late"));
        if(role!="qa_late"&&role!="qa_writer"&&role!="qa_lock")return 2;
        Pool pool(std::string("host=")+socket+" port=25436 dbname=postgres user="+role+" connect_timeout=2",1);
        Json out;
        if(op=="inspect")out=late::inspect(pool,d,c);
        else if(op=="current")out=late::current(pool,d,c);
        else if(op=="freeze"||op=="replay"){
            auto f=op=="freeze"?late::freeze:late::replay;
            out=f(pool,d,c,j.at("key"),j.at("deadline"));
        }else if(op=="add"||op=="hash"){
            late::Bundle b{d,c,j.at("control"),j.at("legacy_sha"),j.at("daily_sha"),{}};
            for(size_t i=0;i<4;++i)b.bodies[i]={j.at("raw").at(i),j.at("ms").at(i),j.at("versions").at(i)};
            if(op=="hash")out=late::fingerprint(b);
            else out=late::ingest(pool,b,j.at("pin"));
        }else return 2;
        std::cout<<out.dump()<<'\n';
    }catch(const DbError& e){std::cerr<<e.sqlstate()<<'\n';return 3;}
    catch(...){std::cerr<<"rejected\n";return 2;}
}
