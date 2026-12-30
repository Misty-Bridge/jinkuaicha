#pragma once
#include "jkc/ingest/source.hpp"
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace idx::delivery {
using J=nlohmann::json;
using Ms=std::int64_t;
using Clock=std::function<Ms()>;
using Path=std::filesystem::path;
struct Block:std::runtime_error { using std::runtime_error::runtime_error; };
inline void require(bool yes,const char* reason){if(!yes)throw Block(reason);}
Ms now();
void folder(const Path& path,bool create=false);
class Lock {
    int fd_;
public:
    explicit Lock(const Path& file);
    Lock(const Lock&)=delete;
    Lock& operator=(const Lock&)=delete;
    ~Lock();
};
std::string read_file(const Path& file,size_t limit=1024*1024);
void save(const Path& file,std::string_view bytes,bool replace);
bool digest(std::string_view text);
std::string hash(const J& record);
std::string compact(const J& record);
Ms number(const J& record,const char* key);
std::string str(const J& record,const char* key);
J parse(std::string_view raw);
J response(const std::string& code);
}
