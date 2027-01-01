// Operator-installed single-writer gate. Neither a daemon nor a scheduler.
// The active program replaces this process and keeps the same PID and lock FD.
#include <openssl/evp.h>
#include <linux/magic.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <fcntl.h>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace {
using Text=std::string_view;
constexpr Text version="jkc.writer.gate.v1";
constexpr std::size_t max_size=128U*1024U*1024U;
[[noreturn]] void reject(const char* reason,int status=78) {
    std::fprintf(stderr,"writer_gate=%s\n",reason);
    std::_Exit(status);
}
void need(bool value,const char* reason) {
    if(!value) reject(reason);
}
struct Handle {
    int fd;
    explicit Handle(int value) : fd(value) {need(fd>=3,"open");}
    ~Handle(){close(fd);}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
};

struct Hash {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(),EVP_MD_CTX_free};
    Hash(){need(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"hash");}
    void add(Text data){
        need(EVP_DigestUpdate(ctx.get(),data.data(),data.size())==1,"hash");
    }
    void part(Text data){add(data);add(Text("\0",1));}
    std::string finish(){
        std::array<unsigned char,EVP_MAX_MD_SIZE> buf{};
        unsigned int len=0;
        need(EVP_DigestFinal_ex(ctx.get(),buf.data(),&len)==1 && len==32,"hash");
        const char hex[]="0123456789abcdef";
        std::string out;
        for(unsigned int i=0;i<len;++i){out+=hex[buf[i]>>4];out+=hex[buf[i]&15];}
        return out;
    }
};

struct stat info(int fd,bool directory=false,bool single_link=true) {
    struct stat st{};
    need(fstat(fd,&st)==0 && st.st_uid==0 && !(st.st_mode&06022),"not_protected");
    if(directory)need(S_ISDIR(st.st_mode),"directory");
    else need(S_ISREG(st.st_mode) && (!single_link || st.st_nlink==1),"regular_file");
    return st;
}
std::string image_hash(int fd){
    auto st=info(fd,false,false);
    need((st.st_mode&0111)!=0 && st.st_size>0 && st.st_size<=static_cast<off_t>(max_size),"image");
    Hash dig;
    std::array<char,65536> b{};
    off_t total=0;
    for(;;){
        auto n=read(fd,b.data(),b.size());
        if(n<0 && errno==EINTR)continue;
        if(n==0)break;
        need(n>0 && n<=st.st_size-total,"image");
        if(!total)need(n>=4 && Text(b.data(),4)==Text("\177ELF",4),"elf");
        dig.add(Text(b.data(),static_cast<std::size_t>(n)));
        total+=n;
    }
    need(total==st.st_size,"image");
    return dig.finish();
}
std::string command(int argc,char** argv,int fd) {
    std::array<char,4096> cwd{};
    need(getcwd(cwd.data(),cwd.size())!=nullptr,"cwd");
    Hash h;
    h.part(version);
    h.part(argv[2]);
    h.part(cwd.data());
    h.part(std::to_string(geteuid()));
    h.part(std::to_string(getegid()));
    h.part(image_hash(fd));
    for(int i=4;i<argc;++i){
        Text arg=argv[i];
        need(!arg.empty() && arg.size()<=4096 && arg.find_first_of("\r\n")==Text::npos,"argument");
        h.part(arg);
    }
    return h.finish();
}
void gate(int argc,char** argv) {
    need(argc>=5 && argc<=68 && Text(argv[3])=="--" && argv[4][0]=='/',"arguments");
    Text mode=argv[1],side=argv[2];
    need(mode=="--pin" || mode=="--check" || mode=="--exec","mode");
    need(side=="legacy" || side=="market" || side=="maintenance","side");
    rlimit none{0,0};
    need(getuid()!=0 && geteuid()==getuid() && getgid()!=0 && getegid()==getgid() &&
        setrlimit(RLIMIT_CORE,&none)==0,"actor");
    // Symlinks to a root-owned interpreter are allowed. Execute the verified
    // descriptor itself. Interpreter modules remain a separate release pin.
    Handle binary(open(argv[4],O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY));
    auto digest=command(argc,argv,binary.fd);
    if(mode=="--pin"){std::puts(digest.c_str());return;}
#ifdef JKC_GATE_FIXTURE
    const char* root=std::getenv("JKC_GATE_FIXTURE_DIR");
    need(root && Text(root).starts_with("/tmp/jkc-gate-case-") &&
         Text(root).find('/',5)==Text::npos,"fixture_path");
#else
    constexpr auto root="/var/lib/jkc-market-gate";
#endif
    Handle dir(open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
    info(dir.fd,true);
    struct statfs fs{};
    need(fstatfs(dir.fd,&fs)==0 &&
         (fs.f_type==EXT4_SUPER_MAGIC || fs.f_type==XFS_SUPER_MAGIC ||
          fs.f_type==BTRFS_SUPER_MAGIC || fs.f_type==TMPFS_MAGIC),"local_fs");
    // This inode is created once by the operator. It is never renamed or
    // removed during handoff. The lock survives exec and is released on exit.
    Handle lock(openat(dir.fd,"writer.lock",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
    auto lockinfo=info(lock.fd);
    need(lockinfo.st_size==0 && !(lockinfo.st_mode&0222),"lock_content");
    if(flock(lock.fd,LOCK_EX|LOCK_NB)!=0)reject("busy",75);
    Handle owner(openat(dir.fd,"owner",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
    auto marker=info(owner.fd);
    auto wanted=std::string(version)+" "+argv[2]+" "+digest+"\n";
    std::array<char,160> content{};
    need(!(marker.st_mode&0222) && marker.st_size==static_cast<off_t>(wanted.size()) &&
         read(owner.fd,content.data(),content.size())==marker.st_size &&
         Text(content.data(),wanted.size())==wanted,"not_owner");
    if(mode=="--check"){std::puts("writer_gate=verified");return;}
    need(fcntl(lock.fd,F_SETFD,0)==0,"retain_lock");
    fexecve(binary.fd,argv+4,environ);
    reject("launch");
}
} // namespace

int main(int argc,char** argv) {
    try {gate(argc,argv);return 0;}catch(...) {reject("unexpected");}
}
