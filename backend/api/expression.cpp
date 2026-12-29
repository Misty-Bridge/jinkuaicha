#include "expression.hpp"
#include "market.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace jkc::api {
namespace {
using Names=std::set<std::string,std::less<>>;
const Names fields{
    "open","high","low","close","price","volume","amount","change_pct","nav",
    "premium_rate","realtime_price","realtime_nav","realtime_premium","premium_3d",
    "turnover_rate","volume_ratio","float_share","total_share","limit_up","limit_down",
    "aum","redeem_days","purchase_fee","redeem_fee","purchase_limit"
};
const Names functions{"abs","min","max","round","ifnone"};
const Names comparison{"<","<=",">",">=","==","!="};

[[noreturn]] void invalid() { throw Error(422,"公式无效或超出计算限制"); }

bool digit(char c) { return '0'<=c && c<='9'; }
bool initial(char c) {
    return (c>='a' && c<='z') || (c>='A' && c<='Z') || c=='_' || static_cast<unsigned char>(c)>=128;
}
struct Node {
    std::string op;
    double number=0;
    std::vector<Node> children;
    std::vector<std::string> comparisons;
    explicit Node(std::string name):op(std::move(name)){}
    void push(Node child) { children.push_back(std::move(child)); }
};
struct Parser {
    std::string_view rest;
    std::string token;
    double number=0;
    Names names;
    int nodes=0;
    explicit Parser(std::string_view text):rest(text) { next(); }
    void next() {
        auto start=rest.find_first_not_of(" \t\r\n");
        if (start==std::string_view::npos) { rest={}; token.clear(); return; }
        rest.remove_prefix(start);
        const char c=rest.front();
        if (digit(c) || c=='.') {
            auto [end,err]=std::from_chars(rest.data(),rest.data()+rest.size(),number);
            if (err!=std::errc{} || !std::isfinite(number)) invalid();
            token="#";
            rest.remove_prefix(end-rest.data());
        } else if (initial(c)) {
            std::size_t i=1;
            while (i<rest.size() && (initial(rest[i]) || digit(rest[i]))) ++i;
            token=rest.substr(0,i);
            rest.remove_prefix(i);
        } else {
            if (std::string_view("+-*/%!?():<>=,").find(c)==std::string_view::npos) invalid();
            auto pair=rest.substr(0,2);
            token=pair=="**" || comparison.count(pair)?pair:rest.substr(0,1);
            rest.remove_prefix(token.size());
        }
    }
    bool accept(std::string_view symbol) {
        if (token!=symbol) return false;
        next();
        return true;
    }
    void expect(std::string_view symbol) { if (!accept(symbol)) invalid(); }

    static int precedence(std::string_view op) {
        if (op=="?" || op=="if") return 1;
        if (comparison.count(op)) return 2;
        if (op=="+" || op=="-") return 3;
        if (op=="*" || op=="/" || op=="%") return 4;
        if (op=="**") return 6;
        return 0;
    }
    void count() { if (++nodes>100) invalid(); }

    Node atom(int depth) {
        if (accept("(")) {
            auto value=parse(depth+1);
            expect(")");
            return value;
        }
        count();
        if (token=="#") {
            Node result("#");
            result.number=number;
            next();
            return result;
        }
        if (accept("-")) {
            Node result("negate");
            result.push(parse(depth+1,5));
            return result;
        }
        if (token.empty() || !initial(token.front()) || token=="if" || token=="else") invalid();
        auto name=token;
        next();
        if (!accept("(")) {
            if (!fields.count(name)) names.insert(name);
            return Node("$"+name);
        }
        if (!functions.count(name)) invalid();
        Node call(name);
        do { call.push(parse(depth+1)); } while (accept(","));
        expect(")");
        auto n=call.children.size();
        if ((name=="abs" && n!=1) || (name=="round" && n>2) ||
            (name=="ifnone" && n!=2) || ((name=="min" || name=="max") && n<2)) invalid();
        return call;
    }

    Node parse(int depth=1,int threshold=1) {
        if (depth>24) invalid();
        auto left=atom(depth);
        while (precedence(token)>=threshold) {
            count();
            const auto op=token;
            const int priority=precedence(op);
            next();
            if (priority==1) {
                Node choice("?");
                if (op=="if") {
                    choice.push(parse(depth+1,2));
                    expect("else");
                    choice.push(std::move(left));
                } else {
                    choice.push(std::move(left));
                    choice.push(parse(depth+1));
                    expect(":");
                }
                choice.push(parse(depth+1));
                left=std::move(choice);
            } else if (priority==2) {
                Node chain("compare");
                chain.push(std::move(left));
                chain.comparisons.push_back(op);
                chain.push(parse(depth+1,3));
                while (comparison.count(token)) {
                    count();
                    chain.comparisons.push_back(token);
                    next();
                    chain.push(parse(depth+1,3));
                }
                left=std::move(chain);
            } else {
                Node result(op);
                result.push(std::move(left));
                result.push(parse(depth+1,priority+(op=="**"?0:1)));
                left=std::move(result);
            }
        }
        return left;
    }
};

struct Scalar {
    double value;
    bool boolean=false;
};
using Value=std::optional<Scalar>;
using Context=std::map<std::string,Value,std::less<>>;

Value real(double x) {
    if (!std::isfinite(x)) return std::nullopt;
    return Scalar{x};
}
Value round_decimal(double x,double precision) {
    if (precision!=std::trunc(precision) || std::abs(precision)>15) return std::nullopt;
    if (precision<0) {
        const double scale=std::pow(10,-precision);
        return real(std::nearbyint(x/scale)*scale);
    }
    // Decimal rendering uses the original binary value and ties to even.
    char buffer[350];
    const auto [end,err]=std::to_chars(buffer,buffer+sizeof buffer,x,std::chars_format::fixed,
                                        static_cast<int>(precision));
    if (err!=std::errc{}) return std::nullopt;
    double result;
    auto [finish,error]=std::from_chars(buffer,end,result);
    if (finish!=end || error!=std::errc{}) return std::nullopt;
    return real(result);
}
bool compare(const std::string& op,double x,double y) {
    if (op==">") return x>y;
    if (op=="<") return x<y;
    if (op==">=") return x>=y;
    if (op=="<=") return x<=y;
    if (op=="==") return x==y;
    return x!=y;
}
Value evaluate_node(const Node& node,const Context& context) {
    auto arg=[&](std::size_t i){return evaluate_node(node.children.at(i),context);};
    const auto& op=node.op;
    if (op=="#") return real(node.number);
    if (op[0]=='$') return context.at(op.substr(1));
    auto first=arg(0);
    if (op=="ifnone") return first?first:arg(1);
    if (!first) return std::nullopt;
    double a=first->value;
    if (op=="?") return arg(a!=0?1:2);
    if (op=="abs") return real(std::abs(a));
    if (op=="negate") return real(-a);
    if (op=="round" && node.children.size()==1) return round_decimal(a,0);
    if (op=="compare" || op=="min" || op=="max") {
        bool ok=true;
        for (std::size_t i=1;i<node.children.size();++i) {
            auto current=arg(i);
            if (!current) return std::nullopt;
            if (op=="compare") {
                ok=ok && compare(node.comparisons[i-1],a,current->value);
                a=current->value;
            } else a=op=="min"?std::min(a,current->value):std::max(a,current->value);
        }
        if (op=="compare") return Scalar{ok?1.0:0.0,true};
        return real(a);
    }
    auto next=arg(1);
    if (!next) return std::nullopt;
    double b=next->value;
    if (op=="+") return real(a+b);
    if (op=="-") return real(a-b);
    if (op=="*") return real(a*b);
    if (op=="/" && b!=0) return real(a/b);
    if (op=="%" && b!=0) {
        const auto r=std::fmod(a,b);
        return real(r!=0 && std::signbit(r)!=std::signbit(b)?r+b:r);
    }
    if (op=="**" && std::abs(b)<=1024) return real(std::pow(a,b));
    if (op=="round") return round_decimal(a,b);
    return std::nullopt;
}

Value input(const Json& row,const std::string& name) {
    static const std::map<std::string,const char*> aliases{
        {"premium_3d","avg_premium_3d"},{"purchase_fee","purchase_fee_rate"},
        {"redeem_fee","redemption_fee_rate"},{"realtime_nav","est_nav"},
        {"realtime_premium","est_premium_rate"}
    };
    const auto it=aliases.find(name);
    const auto& n=field(row,it==aliases.end()?name.c_str():it->second);
    return finite_number(n)?real(n.get<double>()):std::nullopt;
}
} // namespace

struct FormulaProgram::Impl {
    std::vector<std::pair<std::string,Node>> ordered;
};
FormulaProgram::FormulaProgram(const Definitions& items) {
    if (items.size()>10) throw Error(422,"每人最多保存 10 个公式");
    struct Definition { Node tree; Names dependencies; };
    std::map<std::string,Definition> pending;
    for (const auto& [name,text]:items) {
        if (name.empty() || name.size()>400 || text.empty() || text.size()>4000 ||
            fields.count(name) || functions.count(name) || name=="if" || name=="else" ||
            pending.count(name)) throw Error(422,"公式名称重复或与系统名称冲突");
        Parser parser(text);
        auto tree=parser.parse();
        if (!parser.token.empty()) invalid();
        pending.emplace(name,Definition{std::move(tree),std::move(parser.names)});
    }
    auto compiled=std::make_shared<Impl>();
    Names bound;
    while (!pending.empty()) {
        const auto next=std::find_if(pending.begin(),pending.end(),[&](const auto& x){
            const auto& deps=x.second.dependencies;
            return std::includes(bound.begin(),bound.end(),deps.begin(),deps.end());
        });
        if (next==pending.end()) throw Error(422,"未知字段或循环引用");
        bound.insert(next->first);
        compiled->ordered.emplace_back(next->first,std::move(next->second.tree));
        pending.erase(next);
    }
    impl_=std::move(compiled);
}
Json FormulaProgram::evaluate(const Json& row) const {
    Context context;
    for (const auto& name:fields) context.emplace(name,input(row,name));
    Json out=Json::object();
    for (const auto& [name,tree]:impl_->ordered) {
        const auto result=evaluate_node(tree,context);
        context.emplace(name,result);
        if (!result) out[name]=nullptr;
        else if (result->boolean) out[name]=result->value!=0;
        else out[name]=result->value;
    }
    return out;
}
} // namespace jkc::api
