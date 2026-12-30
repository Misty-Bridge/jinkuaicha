#include "http.hpp"
#include "jkc/ingest/basic.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>

using namespace std;
namespace fs=std::filesystem;
using jkc::ingest::sha256;
using J=nlohmann::json;
struct Instrument {
    string id,code,kind;
    bool cni()const{return code.starts_with("399");}
    string url()const{
        if(cni())return "https://hq.cnindex.com.cn/market/market/getIndexDailyDataWithDataFormat?indexCode="+code+
            "&startDate=2018-01-01&endDate=2026-12-29&frequency=day";
        return "https://www.csindex.com.cn/csindex-home/perf/index-perf?indexCode="+code+
            "&startDate=20180101&endDate=20261229";
    }
    string stem()const{
        if(code=="000300")return "csi300";
        return (cni()?"cni":"csi")+code;
    }
};
// Fixed pilot identities; total-return variants must be confirmed in the
// issuer's payload before use. Never treat a formatted code as confirmation.
vector<Instrument> requested(const string& kind){
    vector<Instrument> ids;
    if(kind=="bond"){
        for(string i:{"000012","000013","000022","000061"})ids.push_back({"sh"+i,i,kind});
    }else if(kind=="price"||kind=="total"){
        for(string i:{"000300","000016","000905","000852","399006","000928","000932","000933"}){
            bool sz=i.starts_with("399");
            string code=kind=="price"?i:(sz?"399606":"H"+i.substr(1));
            ids.push_back({(sz?"sz":"sh")+i,code,kind});
        }
    }else throw runtime_error("unknown panel");
    return ids;
}
string readfile(const fs::path& p){
    if(!fs::is_regular_file(p)||fs::file_size(p)>8*1024*1024)throw runtime_error("missing archive");
    ifstream in(p,ios::binary);
    string s((istreambuf_iterator<char>(in)),{});
    if(s.size()!=fs::file_size(p))throw runtime_error("archive length");
    return s;
}
void createfile(const fs::path& p,const string& s){
    if(fs::exists(p))throw runtime_error("already exists");
    ofstream f(p,ios::binary);
    f<<s;f.close();
    if(!f)throw runtime_error("output");
}
const J& observations(const Instrument& i,const J& doc){
    auto& data=doc.at("data");
    if(i.cni()){
        if(doc.at("code")!=200||data.at("indexCode")!=i.code||data.at("item").at(0)!="timestamp"||
           data.at("item").at(5)!="close")throw runtime_error("CNI layout");
        return data.at("data");
    }
    if(doc.at("code")!="200")throw runtime_error("CSI status");
    return data;
}
void fetch(const fs::path& root,string kind){
    fs::create_directories(root);
    idx::HistoryClient client;
    for(auto& inst:requested(kind)){
        fs::path f=root/(inst.stem()+".json");
        if(fs::exists(f)){cout<<inst.id<<" present"<<endl;continue;}
        auto r=client.get(inst.url());
        auto doc=J::parse(r.bytes);
        auto& data=observations(inst,doc);
        if(!data.is_array()||data.empty()){cerr<<"no rows "<<inst.code<<endl;continue;}
        if(!inst.cni()&&data.at(0).at("indexCode")!=inst.code)throw runtime_error("CSI symbol");
        J receipt={{"id",inst.id},{"source_code",inst.code},{"url",inst.url()},
                   {"started_ms",r.start_ms},{"received_ms",r.received_ms},
                   {"evidence","retrospective"},{"input_sha256",sha256(r.bytes)}};
        createfile(root/(inst.stem()+".receipt.json"),receipt.dump()+"\n");
        createfile(f,r.bytes);
        cout<<inst.code<<" "<<data.size()<<" "<<r.received_ms<<endl;
    }
}
#include "issuer_archive.inc"
int main(int argc,char**argv)try{
    if(argc==4&&string(argv[1])=="fetch"){fetch(argv[2],argv[3]);return 0;}
    if(argc==4&&string(argv[1])=="assemble"){assemble(argv[2],argv[3]);return 0;}
    return 2;
}catch(const exception& e){cerr<<e.what()<<'\n';return 1;}
