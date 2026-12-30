#pragma once
// Only the offline archival tools use this externally pinned study record.
#include "jkc/ingest/source.hpp"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace index_replay {
inline bool hex_digest(const std::string& s) {
    return s.size()==64 && std::all_of(s.begin(),s.end(),[](char c){
        return ('0'<=c&&c<='9')||('a'<=c&&c<='f');
    });
}
inline nlohmann::json read_lock() {
    const char* path=std::getenv("INDEX_REPLAY_LOCK");
    const char* pin=std::getenv("INDEX_REPLAY_SHA256");
    namespace fs=std::filesystem;
    if(!path||!pin||!hex_digest(pin)||!fs::is_regular_file(fs::symlink_status(path))||fs::file_size(path)>65536)
        throw std::runtime_error("set INDEX_REPLAY_LOCK and INDEX_REPLAY_SHA256 to a reviewed local record");
    std::ifstream in(path,std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)),{});
    if(!in||bytes.empty()||bytes.size()>65536||jkc::ingest::sha256(bytes)!=pin)
        throw std::runtime_error("study record changed");
    auto obj=jkc::ingest::strict_json(bytes);
    if(obj.at("schema")!="index.replay.lock.v1"||!obj.at("sha256").is_object())
        throw std::runtime_error("study record schema");
    return obj;
}
} // namespace index_replay
inline std::string study_pin(const char* k) {
    static const auto record=index_replay::read_lock();
    auto pin=record.at("sha256").at(k).get<std::string>();
    if(!index_replay::hex_digest(pin))throw std::runtime_error("study digest format");
    return pin;
}
