// Initial availability probe and separately approved remaining nine series.
// No fund observations or fitted values. Keep the real first receipts.
#include "../http.hpp"
#include "jkc/ingest/basic.hpp"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
namespace fs=std::filesystem;
using namespace std;
using J=nlohmann::json;

int main(int argc,char** argv)try{
    const bool additional=argc==3&&string_view(argv[2])=="--remaining-nine";
    if(argc!=2&&!additional)return 2;
    const fs::path root=argv[1];
    if(!fs::create_directory(root))throw runtime_error("new probe directory required");
    auto save=[&](const string& key,const string& body){
        ofstream out(root/key,ios::binary);out<<body;out.close();
        if(!out)throw runtime_error("write");
    };
    idx::HistoryClient transport;
    const vector<string> symbols=additional?
        vector<string>{"000300","000016","000905","000928","000932","000933","000012","000013","000022"}:
        vector<string>{"000852","000061","399006"};
    for(const string& symbol:symbols){
        const bool cn=symbol=="399006";
        const auto url=cn?"https://hq.cnindex.com.cn/market/market/getIndexDailyDataWithDataFormat?indexCode="+symbol+
                 "&startDate=2015-01-01&endDate=2017-12-31&frequency=day":
                 "https://www.csindex.com.cn/csindex-home/perf/index-perf?indexCode="+symbol+
                 "&startDate=20150101&endDate=20171231";
        auto reply=transport.get(url);
        const auto digest=jkc::ingest::sha256(reply.bytes);
        J metadata={{"url",url},{"input_sha256",digest},{"formal_eligible",false},
                    {"purpose",additional?"early_shanghai_sensitivity":"availability_probe_only"},{"started_ms",reply.start_ms},
                    {"received_ms",reply.received_ms},{"historical_publication",nullptr}};
        save(symbol+".receipt.json",metadata.dump(2)+"\n");
        save(symbol+".json",reply.bytes);
        const auto doc=J::parse(reply.bytes);
        if(cn&&(doc.at("code")!=200||doc.at("data").at("indexCode")!=symbol||
               doc.at("data").at("item").at(5)!="close"))throw runtime_error("CNI identity");
        if(!cn&&doc.at("code")!="200")throw runtime_error("CSI status");
        const auto& rows=cn?doc.at("data").at("data"):doc.at("data");
        if(!rows.is_array()||rows.empty())throw runtime_error("empty");
        cout<<symbol<<" "<<rows.size()<<" source rows "<<digest<<endl;
    }
}catch(const exception& e){cerr<<e.what()<<'\n';return 1;}
