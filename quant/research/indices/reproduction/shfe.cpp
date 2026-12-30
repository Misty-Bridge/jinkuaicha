#include "http.hpp"
#include "jkc/ingest/basic.hpp"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

namespace fs=std::filesystem;
using namespace std;
using J=nlohmann::json;
using jkc::ingest::sha256;

static const map<string,string> series={
    {"SHFECIIM","INCI"},{"SHFECIERIM","INEI"},
    {"SHFECISC","SCCI"},{"SHFECIERSC","SCEI"},
    {"SHFECIAU","AUCI"},{"SHFECIERAU","AUEI"},
    {"SHFEAGCI","AGCI"},{"SHFEAGCIER","AGEI"}
};
string remote(const string& id){
    return "https://www.shfe.com.cn/data/tradedata/shfeindexdata/shfeci-all-"+id+"-kline.dat";
}
string bytes(const fs::path& path){
    if(!fs::is_regular_file(path)||fs::file_size(path)>8*1024*1024)throw runtime_error("invalid input");
    ifstream in(path,ios::binary);
    string s((istreambuf_iterator<char>(in)),{});
    if(s.size()!=fs::file_size(path))throw runtime_error("read failed");
    return s;
}
void create(const fs::path& p,const string& contents){
    if(fs::exists(p))throw runtime_error("use a new revision directory");
    ofstream f(p,ios::binary);
    f<<contents;
    f.close();
    if(!f)throw runtime_error("write failed");
}
J checked(const string& id,const string& s){
    auto x=J::parse(s).at("ci_data");
    if(x.at("index_id")!=id||x.at("errorCode")!=0||x.at("data").empty()||
       !x.at("data").is_array()||x.at("index_name").get<string>().find("("+series.at(id)+")")==string::npos)
        throw runtime_error("unexpected SHFE identity");
    return x;
}
void fetch(const fs::path& root){
    fs::create_directories(root);
    idx::HistoryClient client;
    for(auto& [id,label]:series){
        fs::path p=root/(id+".dat");
        if(fs::exists(p)){
            auto x=checked(id,bytes(p));
            cout<<id<<" already present "<<x.at("data").size()<<endl;
            continue;
        }
        auto r=client.get(remote(id));
        auto x=checked(id,r.bytes);
        J m={{"source",remote(id)},{"id",id},{"started_ms",r.start_ms},{"received_ms",r.received_ms},
             {"input_sha256",sha256(r.bytes)},{"evidence","retrospective"}};
        create(root/(id+".json"),m.dump()+"\n");
        create(p,r.bytes);
        cout<<id<<" "<<x.at("data").size()<<" "<<r.received_ms<<endl;
    }
}
#include "shfe_archive.inc"
int main(int argc,char**argv)try{
    if(argc==3&&string(argv[1])=="fetch"){fetch(argv[2]);return 0;}
    if(argc==5&&string(argv[1])=="assemble"){build(argv[2],argv[3],argv[4]);return 0;}
    return 2;
}catch(const exception& e){cerr<<e.what()<<'\n';return 1;}
