#include "internal.hpp"
#ifdef JKC_PNG
#include <png.h>
#endif
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <memory>

namespace jkc::identity {
bool has_png() {
#ifdef JKC_PNG
    return true;
#else
    return false;
#endif
}
std::string cleaned_png(std::string_view data) {
#ifdef JKC_PNG
    require(data.size()<=1200000,413);
    auto bytes=reinterpret_cast<const unsigned char*>(data.data());
    require(data.size()>=45 && png_sig_cmp(bytes,0,8)==0);
    // Accept a single bounded PNG, never animation, compressed text or profiles.
    bool end=false;
    for(size_t at=8;at<data.size();) {
        require(data.size()-at>=12);
        const auto len=png_get_uint_32(bytes+at);
        require(len<=data.size()-at-12);
        auto type=data.substr(at+4,4);
        require(type=="IHDR" || type=="IDAT" || type=="PLTE" || type=="tRNS" ||
                type=="sRGB" || type=="gAMA" || type=="pHYs" || type=="cHRM" || type=="IEND");
        at+=len+12;
        if (type=="IEND") {
            require(!len && at==data.size());
            end=true;
        }
    }
    require(end);
    png_image img{};
    img.version=PNG_IMAGE_VERSION;
    auto release=[](png_image* p){png_image_free(p);};
    std::unique_ptr<png_image,decltype(release)> cleanup(&img,release);
    require(png_image_begin_read_from_memory(&img,data.data(),data.size())!=0);
    require(img.width && img.height && img.width<=512 && img.height<=512);
    img.format=PNG_FORMAT_RGBA;
    std::vector<unsigned char> pixels(PNG_IMAGE_SIZE(img));
    require(png_image_finish_read(&img,nullptr,pixels.data(),0,nullptr)!=0);
    png_alloc_size_t size=0;
    require(png_image_write_to_memory(&img,nullptr,&size,0,pixels.data(),0,nullptr)!=0,503);
    require(size<=1200000,413);
    std::string out(size,'\0');
    require(png_image_write_to_memory(&img,out.data(),&size,0,pixels.data(),0,nullptr)!=0,503);
    out.resize(size);
    return out;
#else
    (void)data;
    throw Failure{503};
#endif
}
namespace {
struct FD {
    int value;
    explicit FD(int fd):value(fd){}
    ~FD(){if(value>=0) ::close(value);}
    FD(const FD&)=delete;
    FD& operator=(const FD&)=delete;
};
const char* directory() {
    auto* v=std::getenv("JKC_AVATAR_DIRECTORY");
    return (v && *v)?v:nullptr;
}
FD open_dir() {
    const char* dir=directory();
    require(dir && dir[0]=='/',503);
    const auto fd=::open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    struct stat s{};
    if(fd<0 || fstat(fd,&s)!=0 || !S_ISDIR(s.st_mode) || s.st_uid!=geteuid() || (s.st_mode&0077)) {
        if(fd>=0) ::close(fd);
        throw Failure{503};
    }
    return FD(fd);
}
std::string name(const std::string& id,const std::string& object) {
    require(valid_uuid(id) && valid_uuid(object),503);
    return id+"-"+object+".png";
}
void write_new(const std::string& id,const std::string& object,std::string_view data) {
    auto dir=open_dir();
    const auto filename=name(id,object);
    FD file(openat(dir.value,filename.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600));
    require(file.value>=0,503);
    try {
        while(!data.empty()) {
            const auto rc=write(file.value,data.data(),data.size());
            if(rc<0 && errno==EINTR) continue;
            require(rc>0,503);
            data.remove_prefix(static_cast<size_t>(rc));
        }
        require(fsync(file.value)==0 && fsync(dir.value)==0,503);
    } catch(...) {
        unlinkat(dir.value,filename.c_str(),0);
        throw;
    }
}
std::string bytestream(const std::string& s) {
    static constexpr auto sym="0123456789abcdef";
    std::string result;
    result.reserve(s.size()*2);
    for(unsigned char c:s) {result.push_back(sym[c>>4]);result.push_back(sym[c&15]);}
    return result;
}
std::string fromhex(const std::string& s) {
    require(s.size()<=2400000 && s.size()%2==0,503);
    std::string result;
    result.reserve(s.size()/2);
    auto digit=[](char c) {
        if(c>='0' && c<='9')return c-'0';
        require(c>='a' && c<='f',503);
        return c-'a'+10;
    };
    for(size_t i=0;i<s.size();i+=2)result.push_back(static_cast<char>(16*digit(s[i])+digit(s[i+1])));
    return result;
}
void get(const httplib::Request& req,httplib::Response& res,Pool& pool) {
    auto hash=bearer(req);
    auto db=pool.acquire();
    Transaction tx(db);
    auto id=self(db,hash,true).at("id").get<std::string>();
    require(features().avatars,503);
    auto row=db.exec("SELECT avatar_id FROM jkc_identity.accounts WHERE id=$1 AND avatar_id IS NOT NULL",{id});
    require(!row.empty(),404);
    auto key=row.get(0,"avatar_id");
    const auto stored=[&] {
        auto r=db.exec("SELECT encode(png,'hex') AS png FROM jkc_identity.avatars WHERE account_id=$1 AND object_id=$2",{id,key});
        require(!r.empty(),503);
        tx.commit();
        res.set_content(fromhex(r.get(0,"png")),"image/png");
    };
    if(directory()) {
        auto dir=open_dir();
        const int fd=openat(dir.value,name(id,key).c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        // An imported object is kept in PG until its owner replaces it.
        // Invalid permissions or symlinks never select the fallback path.
        if (fd<0 && errno==ENOENT) { stored(); return; }
        auto file=std::make_shared<FD>(fd);
        struct stat st{};
        require(file->value>=0 && fstat(file->value,&st)==0 && st.st_uid==geteuid() && S_ISREG(st.st_mode) &&
                !(st.st_mode & 0077) && st.st_nlink==1 && st.st_size>0 && st.st_size<=1200000,503);
        tx.commit();
        res.set_content_provider(static_cast<size_t>(st.st_size),"image/png",
            [file](size_t at,size_t length,httplib::DataSink& sink) {
                char chunk[16384];
                ssize_t n;
                do {n=pread(file->value,chunk,std::min(length,sizeof(chunk)),static_cast<off_t>(at));}
                while(n<0 && errno==EINTR);
                return n>0 && sink.write(chunk,static_cast<size_t>(n));
            });
    } else stored();
}
void put(const httplib::Request& req,httplib::Response& res,Pool& pool) {
    auto hash=bearer(req);
    {
        auto db=pool.acquire();
        self(db,hash,false);
    }
    require(features().avatars,503);
    require(req.get_header_value_count("Content-Type")==1 && req.get_header_value("Content-Type")=="image/png",415);
    auto data=cleaned_png(req.body);
    auto db=pool.acquire();
    Transaction tx(db);
    auto id=self(db,hash,true).at("id").get<std::string>();
    auto keys=db.exec("SELECT gen_random_uuid() AS next,avatar_id AS old FROM jkc_identity.accounts WHERE id=$1",{id});
    auto key=keys.get(0,"next");
    auto prev=keys.maybe(0,"old");
    if(directory()) {
        // Object is immutable. The SQL pointer publishes it after fsync. Never
        // delete it on an ambiguous COMMIT. Unreferenced objects remain private.
        write_new(id,key,data);
        db.exec("DELETE FROM jkc_identity.avatars WHERE account_id=$1",{id});
    } else {
        db.exec(R"(INSERT INTO jkc_identity.avatars(account_id,object_id,png)
          VALUES($1,$2,decode($3,'hex')) ON CONFLICT(account_id) DO UPDATE
          SET object_id=excluded.object_id,png=excluded.png,saved_at=clock_timestamp())",
          {id,key,bytestream(data)});
    }
    require(db.exec("UPDATE jkc_identity.accounts SET avatar_id=$2 WHERE id=$1 AND state='active'",{id,key}).affected()==1,401);
    tx.commit();
    if(directory() && prev) {
        try {
            auto dir=open_dir();
            unlinkat(dir.value,name(id,*prev).c_str(),0);
        } catch(...) { /* private object retained until reconciliation */ }
    }
    ok(res,{{"has_avatar",true}});
}
} // namespace
void add_avatar(httplib::Server& server, Pool& pool) {
    server.Get("/api/v1/auth/avatar",guard(pool,get));
    server.Put("/api/v1/auth/avatar",guard(pool,put));
}
} // namespace jkc::identity
