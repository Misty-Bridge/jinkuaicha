#include "internal.hpp"
#include "mail.hpp"
#include "jkc/origin.hpp"
#include <curl/curl.h>
#include <openssl/crypto.h>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <string_view>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace jkc;
using namespace jkc::identity;
volatile std::sig_atomic_t stopping=0;
void stop(int) { stopping=1; }
std::string option(const char* k) {
    const auto* v=std::getenv(k);
    require(v && *v,503);
    return v;
}
struct File {
    int fd;
    ~File() {if(fd!=-1)close(fd);}
};
struct Credential {
    std::string value;
    explicit Credential(const char* name) {
        auto dir=option("CREDENTIALS_DIRECTORY");
        require(dir.starts_with("/run/credentials/"),503);
        File base{open(dir.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW)};
        File input{openat(base.fd,name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)};
        struct stat st{};
        require(input.fd>=0 && !fstat(input.fd,&st) && S_ISREG(st.st_mode) && st.st_nlink==1 &&
             (st.st_uid==0 || st.st_uid==geteuid()) && !(st.st_mode & 0077) && st.st_size>0 && st.st_size<=1024,503);
        value.resize(st.st_size);
        require(read(input.fd,value.data(),value.size())==st.st_size,503);
        if(value.ends_with("\n"))value.pop_back();
        require(!value.empty() && std::none_of(value.begin(),value.end(),[](unsigned char c){return c<32 || c==127;}),503);
    }
    ~Credential() {OPENSSL_cleanse(value.data(),value.size());}
};
struct Content {
    std::string bytes;
    std::size_t offset=0;
    ~Content(){OPENSSL_cleanse(bytes.data(),bytes.size());}
    static size_t supply(char* dst,size_t sz,size_t count,void* object) {
        auto& self=*static_cast<Content*>(object);
        auto n=std::min(sz*count,self.bytes.size()-self.offset);
        std::memcpy(dst,self.bytes.data()+self.offset,n);
        self.offset+=n;
        return n;
    }
    static size_t discard(char*,size_t sz,size_t count,void*) {return sz*count;}
};
class Transport {
    Credential sender{"mail-address"},password{"mail-access"};
public:
    Transport() {require(normalize_email(sender.value)==sender.value,503);}
    MailResult operator()(const std::string& email,bool verify,const std::string& token) const {
        Content message{verification_message(sender.value,email,verify,token)};
        auto from="<"+sender.value+">",to="<"+email+">";
        std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> conn(curl_easy_init(),curl_easy_cleanup);
        std::unique_ptr<curl_slist,decltype(&curl_slist_free_all)> recipients(
            curl_slist_append(nullptr,to.c_str()),curl_slist_free_all);
        require(conn && recipients,503);
        const auto set=[&](auto opt,auto val){require(curl_easy_setopt(conn.get(),opt,val)==CURLE_OK,503);};
        // A fixed transport is deliberate. Credentials cannot be forwarded to
        // a user-selected SMTP host, redirect, implicit proxy or plaintext port.
        set(CURLOPT_URL,"smtps://smtpdm.aliyun.com:465");
        set(CURLOPT_PROXY,"");
        set(CURLOPT_FOLLOWLOCATION,0L);
        set(CURLOPT_USE_SSL,static_cast<long>(CURLUSESSL_ALL));
        set(CURLOPT_SSL_VERIFYPEER,1L);
        set(CURLOPT_SSL_VERIFYHOST,2L);
        set(CURLOPT_SSLVERSION,static_cast<long>(CURL_SSLVERSION_TLSv1_2));
        set(CURLOPT_USERNAME,sender.value.c_str());
        set(CURLOPT_PASSWORD,password.value.c_str());
        set(CURLOPT_MAIL_FROM,from.c_str());
        set(CURLOPT_MAIL_RCPT,recipients.get());
        set(CURLOPT_NOSIGNAL,1L);
        set(CURLOPT_CONNECTTIMEOUT_MS,3000L);
        set(CURLOPT_TIMEOUT_MS,9000L);
        set(CURLOPT_VERBOSE,0L);
        set(CURLOPT_UPLOAD,1L);
        set(CURLOPT_READFUNCTION,&Content::supply);
        set(CURLOPT_READDATA,&message);
        set(CURLOPT_WRITEFUNCTION,&Content::discard);
        auto result=curl_easy_perform(conn.get());
        long code=0;
        if(curl_easy_getinfo(conn.get(),CURLINFO_RESPONSE_CODE,&code)!=CURLE_OK)return MailResult::unknown;
        if(result==CURLE_OK && code>=200 && code<300 && message.offset==message.bytes.size())
            return MailResult::accepted;
        if((result==CURLE_COULDNT_RESOLVE_HOST || result==CURLE_COULDNT_CONNECT) && message.offset==0)
            return MailResult::offline;
        return code>=500 && code<600?MailResult::rejected:MailResult::unknown;
    }
};
int run(bool once) {
    require(jkc::https_origin(option("JKC_MAIL_PUBLIC_ORIGIN")),503);
    require(enabled("JKC_IDENTITY_MAIL") && enabled("JKC_SMTP_DELIVERY") && enabled("JKC_MAIL_EXCLUSIVE_BUDGET"),503);
    const auto cap=option("JKC_DAILY_MAIL_LIMIT");
    require(cap.size()<=4 && cap.find_first_not_of("0123456789")==std::string::npos);
    const int max_attempts=std::stoi(cap);
    require(max_attempts>0 && max_attempts<=200);
    // A separate, least-privileged local identity DB role. Never use a general
    // API credential or any remote/password-bearing DSN for this process.
    auto host=option("PGHOST");
    require(host.starts_with("/") && host.find(',')==host.npos && !std::getenv("PGHOSTADDR")
            && !std::getenv("PGSERVICE") && !std::getenv("PGPASSWORD"),503);
    Transport sender;
    Pool pool("",1);
    std::signal(SIGTERM,stop);
    std::signal(SIGINT,stop);
    while(!stopping) {
        auto outcome=deliver_one(pool,max_attempts,std::cref(sender));
        if(once)return outcome==MailResult::idle || outcome==MailResult::accepted?0:3;
        const auto pause=outcome==MailResult::accepted?2:outcome==MailResult::idle?5:60;
        for(int n=0;n<pause && !stopping;++n)std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return 0;
}
} // namespace
int main(int argc,char** argv) {
    try {
        rlimit none{0,0};
        require(!setrlimit(RLIMIT_CORE,&none) && !prctl(PR_SET_DUMPABLE,0) && geteuid()!=0);
        require(argc==2 && (std::string_view(argv[1])=="--serve" || std::string_view(argv[1])=="--once"));
        require(curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK,503);
        auto result=run(std::string_view(argv[1])=="--once");
        curl_global_cleanup();
        return result;
    } catch(...) {
        std::cerr<<"mail worker unavailable\n";
        return 2;
    }
}
