#include "registry.hpp"
#include <sys/stat.h>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
namespace jkc::calendar {
namespace fs=std::filesystem;
Raw captured(const fs::path& folder,std::string name) {
    require(name.find_first_not_of("abcdefghijklmnopqrstuvwxyz-0123456789")==name.npos,"fixture_name");
    auto meta=canonical(read_bytes(folder/(name+".json"),4096));
    auto raw=read_bytes(folder/(name+".html"),524288);
    require(meta.at("bytes")==raw.size() && meta.at("sha256")==sha256(raw) &&
            meta.at("fetched_ms").is_number_integer(),"fixture_digest");
    return {meta.at("url").get<std::string>(),std::move(raw),meta.at("fetched_ms").get<Millis>()};
}
void add_file(const fs::path& file,const std::string& text) {
    auto folder=file.parent_path();
    fs::create_directories(folder);
    require(fs::is_directory(fs::symlink_status(folder)),"calendar_path");
    if(fs::exists(fs::symlink_status(file))){
        require(read_bytes(file,text.size())==text,"immutable_conflict");return;
    }
    std::string name=file.string()+".tmp.XXXXXX";
    int fd=::mkstemp(name.data());
    require(fd!=-1,"calendar_temp");
    auto n=::write(fd,text.data(),text.size());
    bool ok=n==ssize_t(text.size()) && ::fsync(fd)==0;
    ok=::close(fd)==0 && ok;
    bool added=ok && ::link(name.c_str(),file.c_str())==0;
    bool exists=ok && !added && errno==EEXIST;
    ::unlink(name.c_str());
    require(added || (exists && read_bytes(file,text.size())==text),"immutable_conflict");
    int dir=::open(folder.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    require(dir!=-1,"calendar_dir");
    bool sync=::fsync(dir)==0;::close(dir);require(sync,"calendar_sync");
}

Json capture(const fs::path& root,int year,const Fetch& fetch,const Clock& now) {
    // Reserve an independent directory *before* the first request. A failed
    // pair leaves no usable calendar. Never rewrite the prior attempt.
    auto start=now();
    require(year>=2025 && year<=2100 && year<=local_year(start)+1,"unsupported_year");
    require(root.is_absolute() && root==root.lexically_normal() && root.has_filename() &&
            fs::is_directory(fs::symlink_status(root.parent_path())),"calendar_path");
    require(::mkdir(root.c_str(),0700)==0,"calendar_capture_exists");
    auto source=[&](bool sh) {
        const auto previous=now();
        auto r=fetch(year,sh);
        const auto checked=now();
        require(previous>=start && previous<=r.fetched_ms && r.fetched_ms<=checked &&
                checked-start<=45000,"source_time");
        parse(year,sh,r,year>2027);
        const auto basename=std::string(sh?"sse-":"szse-")+std::to_string(year);
        const auto folder=root/"evidence";
        const Json meta={{"url",r.url},{"bytes",r.body.size()},{"sha256",sha256(r.body)},
                         {"fetched_ms",r.fetched_ms}};
        add_file(folder/(basename+".html"),r.body);
        add_file(folder/(basename+".json"),meta.dump()+"\n");
        return captured(folder,basename);
    };
    auto sh=source(true);
    auto sz=source(false);
    const auto verified=now();
    require(verified>=sz.fetched_ms && sz.fetched_ms>=sh.fetched_ms &&
            verified-start<=45000,"source_time");
    auto doc=reconcile(year,sh,sz,verified);
    // No implicit authorization. An independent review must supply the
    // resulting version to --verify and to every downstream reader.
    add_file(root/"calendar"/(std::to_string(year)+".json"),doc.dump()+"\n");
    return {{"state","candidate"},{"year",year},{"version",doc.at("version")},
            {"open_days",doc.at("open_days")},{"closed_days",doc.at("closed_days")},
            {"verified_ms",verified}};
}

void publish(const fs::path& root,const Json& doc) {
    int y=doc.at("year").get<int>();
    verify(doc,y,doc.at("version").get<std::string>(),clock_ms());
    add_file(root/"calendar"/(std::to_string(y)+".json"),doc.dump()+"\n");
}
} // namespace jkc::calendar
