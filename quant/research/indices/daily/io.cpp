#include "io.hpp"
#include <atomic>
#include <chrono>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace idx::delivery {
namespace fs=std::filesystem;
using namespace std;
using namespace jkc::ingest;

Ms now(){
    using namespace chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

void folder(const Path& path,bool create){
    if(create&&!fs::exists(path)){
        if(::mkdir(path.c_str(),0700)<0&&errno!=EEXIST)throw Block("directory");
    }
    require(fs::is_directory(path)&&!fs::is_symlink(path),"directory");
}

struct FD {
    int id=-1;
    explicit FD(int handle):id(handle){require(id>=0,"open");}
    FD(const FD&)=delete;
    FD& operator=(const FD&)=delete;
    ~FD(){if(id>=0)::close(id);}
    void sync() const{require(::fsync(id)==0,"fsync");}
};

Lock::Lock(const Path& p):fd_(::open(p.c_str(),O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_RDWR,0600)){
    require(fd_>=0,"lock_file");
    if(::flock(fd_,LOCK_EX|LOCK_NB)){
        ::close(fd_);throw Block("busy");
    }
}
Lock::~Lock(){::close(fd_);}

string read_file(const Path& p,size_t limit){
    FD file(::open(p.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
    struct stat st{};
    require(!::fstat(file.id,&st)&&S_ISREG(st.st_mode)&&st.st_size>0&&
            uintmax_t(st.st_size)<=limit,"size");
    string raw(size_t(st.st_size),'\0');
    size_t pos=0;
    while(pos<raw.size()){
        auto n=::read(file.id,raw.data()+pos,raw.size()-pos);
        if(n<0&&errno==EINTR)continue;
        require(n>0,"short_read");pos+=size_t(n);
    }
    char tail{};
    require(::read(file.id,&tail,1)==0,"trailing");
    return raw;
}

void save(const Path& p,string_view raw,bool replace){
    // One directory, exclusive temporary file, durable file before publication.
    folder(p.parent_path());
    FD dir(::open(p.parent_path().c_str(),O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW|O_RDONLY));
    string temp=(p.parent_path()/".ml10-XXXXXX").string();
    FD f(::mkostemp(temp.data(),O_CLOEXEC));
    try{
        while(!raw.empty()){
            auto n=::write(f.id,raw.data(),raw.size());
            if(n<0&&errno==EINTR)continue;
            require(n>0,"write");raw.remove_prefix(size_t(n));
        }
        f.sync();
        if(replace)require(!::rename(temp.c_str(),p.c_str()),"rename");
        else{
            require(!::link(temp.c_str(),p.c_str()),"immutable");
            require(!::unlink(temp.c_str()),"unlink");
        }
        dir.sync();
    }catch(...){::unlink(temp.c_str());throw;}
}
bool digest(string_view s){
    return s.size()==64&&s.find_first_not_of("0123456789abcdef")==s.npos&&s.find_first_not_of('0')!=s.npos;
}
string hash(const J& j){return sha256(j.dump());}
string compact(const J& j){return j.dump()+"\n";}
Ms number(const J& obj,const char* k){
    const auto& x=obj.at(k);
    require(x.is_number_integer()&&x>0&&x<=9007199254740991LL,"positive_integer");
    return x.get<Ms>();
}
string str(const J& obj,const char* k){
    const auto& s=obj.at(k);
    require(s.is_string()&&!s.get_ref<const string&>().empty(),"string");
    return s.get<string>();
}
J parse(string_view raw){
    try{
        J data=strict_json(raw);
        require(data.is_object(),"object");
        return data;
    }catch(const exception&){throw Block("invalid_json");}
}
J response(const string& code){
    return {{"schema","ml10.c5.v1"},{"status",code},{"authorized",false},
            {"allow_derived_display",false},{"generated_ms",now()}};
}
}
