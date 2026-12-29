#include "archive_plan.hpp"
#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
    using namespace jkc;
    try {
        std::string day, path, expected;
        bool apply=false;
        for (int i=1;i<argc;++i) {
            const std::string flag=argv[i];
            if (flag=="--apply" && !apply) apply=true;
            else if (i+1<argc && flag=="--day" && day.empty()) day=argv[++i];
            else if (i+1<argc && flag=="--batch-file" && path.empty()) path=argv[++i];
            else if (i+1<argc && flag=="--expect" && expected.empty()) expected=argv[++i];
            else throw std::invalid_argument("arguments");
        }
        if (day.empty() || (apply && expected.size()!=64) || (!apply && !expected.empty()))
            throw std::invalid_argument("arguments");
        archive::parse_day(day);
        Json batch={{"trade_date",day},{"batch_id","archive-"+day}};
        if (!path.empty()) {
            // A reviewed public closing packet may be piped in without
            // keeping an additional copy on disk. Never echo its contents.
            std::ifstream input;
            if (path!="-") input.open(path,std::ios::binary);
            std::istream& source=path=="-"?std::cin:input;
            std::string raw;
            std::array<char,16384> chunk;
            while (source) {
                source.read(chunk.data(),chunk.size());
                raw.append(chunk.data(),static_cast<std::size_t>(source.gcount()));
                if (raw.size()>16*1024*1024) throw std::invalid_argument("input too large");
            }
            if (!source.eof() || raw.empty()) throw std::invalid_argument("input");
            auto file=Json::parse(raw);
            if (!file.is_object() || file.value("trade_date",day)!=day)
                throw std::invalid_argument("input date");
            batch.update(file);
        }
        auto* dsn=std::getenv("JKC_DATABASE_URL");
        auto* host=std::getenv("PGHOST");
        if ((!dsn || !*dsn) && (!host || !*host))
            throw std::invalid_argument("database");
        Pool pool(dsn?dsn:"",1);
        const auto result=apply?archive::apply_checked(pool,batch,expected):archive::preview(pool,batch);
        std::cout<<result.dump()<<'\n';
        return apply && result.at("state")!="complete" ? 3 : 0;
    } catch (const DbError& e) {
        std::cerr<<"database error ("<<e.sqlstate()<<")\n";
    } catch (const std::exception&) {
        std::cerr<<"archive refused: check calendar, evidence, authority and reviewed fingerprint\n"
                 <<"usage: jkc_archive --day YYYY-MM-DD [--batch-file path|-] [--apply --expect SHA256]\n";
    }
    return 2;
}
