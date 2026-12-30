// Numerical parity and latency, without reading transaction prices or directions.
#include "csv.hpp"
#include <bit>
#include <cstring>
#include <iostream>
#include <vector>
#include <numeric>
#ifdef __linux__
#include <sys/resource.h>
#endif
using namespace rf21;
using namespace rf21::io;
namespace {
using Timer=std::chrono::steady_clock;
double elapsed_seconds(Timer::time_point t) {return std::chrono::duration<double>(Timer::now()-t).count();}
std::string schema() {
    std::string s="date,code,visible,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus,realized,error";
    for(int i=0;i<13;++i) s+=",x"+std::to_string(i);
    for(int i=0;i<36;++i) s+=",y"+std::to_string(i);
    return s;
}
template<class T>
T load(std::ifstream& in) {
    static_assert(std::endian::native==std::endian::little && std::is_trivially_copyable_v<T>);
    T data{};
    require(bool(in.read(reinterpret_cast<char*>(data.data()),sizeof(data))),"missing oracle rows");
    return data;
}
void exhausted(std::ifstream& in) {
    require(in.peek()==std::char_traits<char>::eof() && !in.bad(),"reference rows left");
}
struct Comparison {
    double gap=0;
    std::size_t entries=0,neq=0;
    void add(const Tails& a,const Tails& b) {
        for(std::size_t i=0;i<a.size();++i) {
            require(std::isfinite(a[i])&&std::isfinite(b[i]),"nonfinite");
            gap=std::max(gap,std::abs(a[i]-b[i]));
            ++entries;
            neq+=std::bit_cast<std::uint64_t>(a[i])!=std::bit_cast<std::uint64_t>(b[i]);
        }
    }
};
}
int main(int argc,char** argv) try {
    require(argc==5,"rf21_replay MODEL_DIRECTORY SHA256 TRAIN.csv RESULT.csv");
    fs::path dir(argv[1]);
    auto start=Timer::now();
    auto model=Forest::load(dir/"forest.txt",argv[2]);
    double opened=elapsed_seconds(start);
    Csv src(argv[3],schema());
    std::ifstream ref(dir/"reference.f64",std::ios::binary);
    Comparison main,edge,roots;
    Tails total{};
    std::vector<Fields> cases;
    while(src.read()) {
        auto d=[&](int i) {return num<double>(src.v[i]);};
        Fields f{d(3),d(4),d(5),d(6),d(7),num<int>(src.v[8]),num<int>(src.v[9]),d(10),d(11),d(12),d(13)};
        auto x=features(f);
        for(int i=0;i<13;++i) require(double(x[i])==d(16+i),"feature drift");
        require(10000*std::log(d(14)/f.cls)==d(15),"label drift");
        auto y=targets(d(15),f.q);
        for(int i=0;i<36;++i) {require(y[i]==d(29+i),"target drift");total[i]+=y[i];}
        main.add(model.predict(f),load<Tails>(ref));
        cases.push_back(f);
    }
    exhausted(ref);
    require(cases.size()==model.samples(),"training rows");
    for(double& c:total) c/=double(cases.size());
    roots.add(total,model.unconditional());
    std::ifstream x(dir/"boundary.f32",std::ios::binary),y(dir/"boundary.f64",std::ios::binary);
    for(std::size_t i=0;i<3*(model.nodes()-model.leaves());++i)
        edge.add(model.predict_features(load<Vector>(x)),load<Tails>(y));
    exhausted(x);exhausted(y);
    require(!main.neq && !edge.neq && !roots.neq,"sklearn parity");
    auto out=output(argv[4]);
    out<<"metric,value\n";
    auto emit=[&](Str key,auto value) {out<<key<<','<<value<<'\n';};
    emit("training_rows",cases.size());emit("native_entries",main.entries);emit("native_gap",main.gap);
    emit("native_bit_changes",main.neq);emit("neighbors",edge.entries/36);emit("neighbor_entries",edge.entries);
    emit("boundary_bit_changes",edge.neq);emit("boundary_gap",edge.gap);emit("mean_gap",roots.gap);
    emit("text_bytes",fs::file_size(dir/"forest.txt"));emit("reserved_bytes",model.memory_bytes());
    emit("nodes",model.nodes());emit("leaves",model.leaves());emit("open_seconds",opened);
    // Warm measurements count the full Fields -> 13 binary32 -> 36 tails path
    // and exclude CSV and oracle IO. No task pool and no model mutation.
    std::array<double,7> wall{};
    double consumed=0;
    for(auto& w:wall) {
        start=Timer::now();
        for(const auto& f:cases) {
            auto p=model.predict(f);
            consumed+=p[0]+p[18]+p[35];
        }
        w=elapsed_seconds(start);
        emit("pass_seconds",w);
    }
    std::sort(wall.begin(),wall.end());
    emit("median_us",wall[3]*1.e6/cases.size());
    emit("best_us",wall[0]*1.e6/cases.size());
    emit("worst_us",wall[6]*1.e6/cases.size());
    emit("median_rows_per_second",cases.size()/wall[3]);
    emit("checksum",consumed);
#ifdef __linux__
    struct rusage stat{};
    if(!getrusage(RUSAGE_SELF,&stat)) emit("reader_peak_kib",stat.ru_maxrss);
#endif
    out.close();
    std::cout<<"PASS "<<main.entries<<" fields, "<<edge.entries<<" neighbors, "<<roots.entries
             <<" means exactly equal; median_us="<<wall[3]*1.e6/cases.size()<<'\n';
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
