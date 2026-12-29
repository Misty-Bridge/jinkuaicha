#pragma once
#include "calendar_reader.hpp"
#include "http.hpp"
#include <set>
namespace jkc::calendar {
struct Year {
    Json record;
    std::set<std::string> reopens;
    std::set<std::string> weekend_closures;
    Json days;
};
Year parse(int year,bool shanghai,const Raw& input,bool standing=false);
Json reconcile(int year,const Raw& sse,const Raw& szse,Millis verified);
Raw captured(const std::filesystem::path& folder,std::string name);
void publish(const std::filesystem::path& root,const Json& doc);
}
