#include "jkc/ingest/qt.hpp"
#include "jkc/ingest/source.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
struct Entry { string category,name,listed; };
struct SourceList {
    string id;
    bool complete=false;
    int batches=0, failed=0;
    std::map<string,Entry> entries;
    std::set<string> seen;
    string digests,source_day;
    int expected=0,pages=0,page_size=0;
    explicit SourceList(string name) : id(std::move(name)) {}
    bool has(View category) const {
        return std::any_of(entries.begin(),entries.end(),[&](const auto& pair){
            return pair.second.category==category && pair.second.name.find("货币")==string::npos;
        });
    }
};
void require(bool ok) { if (!ok) throw FeedError("scan_invalid"); }
int count(const Json& raw) {
    auto v=raw.is_string()?raw.get<string>():raw.dump();
    require(!v.empty() && v.size()<=6 && v.find_first_not_of("0123456789")==string::npos);
    int n=std::stoi(v);
    require(n>0 && n<=10000);
    return n;
}
string segment(View code) {
    auto c=code.substr(0,3);
    if (c=="501" || c=="502" || c=="506" || code.starts_with("16")) return "LOF";
    if (c=="508" || c=="180") return "REITs";
    for (View prefix:{"15","51","52","53","55","56","58"})
        if (code.starts_with(prefix)) return "ETF";
    return {};
}
string classify(string name,View code) {
    for (auto& c:name) if (c>='a' && c<='z') c+=('A'-'a');
    if (name.find("LOF")!=View::npos) return "LOF";
    if (name.find("REIT")!=View::npos) return "REITs";
    if (name.find("ETF")!=View::npos) return "ETF";
    return segment(code);
}

string code_from_link(View url) {
    string value;
    for (auto p=url.find("code=");p!=View::npos;p=url.find("code=",p+5)) {
        if (p && View(" ?&'\"(").find(url[p-1])==View::npos) continue;
        auto key=url.substr(p+5,6);
        require(valid_code(key) && key.starts_with("1") && value.empty());
        require(url.size()==p+11 || View("&'\") \r\n").find(url[p+11])!=View::npos);
        value=string(key);
    }
    require(!value.empty());
    return value;
}

void parse_page(SourceList& s,bool sh,View raw,const string& today,int page) {
    auto doc=strict_json(raw);
    s.digests+=sha256(raw);
    if (sh && doc.contains("rc")) require(doc.at("rc")==0);
    auto& part=sh?doc.at("data"):doc.at(0);
    int n=count(sh?part.at("total"):part.at("metadata").at("recordcount"));
    int size=100, pages=(n+99)/100;
    string source_day;
    if (!sh) {
        // SZSE may cap the requested PAGESIZE=100 to 20. Check the actual
        // response metadata and every page against the immutable first page.
        auto& meta=part.at("metadata");
        pages=count(meta.at("pagecount"));
        if (meta.contains("pagesize")) size=count(meta.at("pagesize"));
        else require(pages==1 && n<=100);
        if (meta.contains("pageno")) require(count(meta.at("pageno"))==page);
        else require(pages==1 && page==1);
        if (meta.contains("subname")) {
            source_day=trim(meta.at("subname").get<string>());
            require(iso_day(source_day) && source_day<=today);
        }
    }
    require(size>=1 && size<=100 && pages<=100 && pages==(n+size-1)/size && page>=1 && page<=pages);
    if (page==1) {
        s.expected=n;s.pages=pages;s.page_size=size;s.source_day=source_day;
    }
    require(n==s.expected && pages==s.pages && size==s.page_size && source_day==s.source_day);
    auto& rows=part.at(sh?"diff":"data");
    require(rows.is_array() && rows.size()==std::size_t(std::min(size,n-size*(page-1))));
    for (auto& row:rows) {
        string c=sh?row.at("f12").get<string>():code_from_link(row.at("sys_key").get<string>());
        require(valid_code(c) && c[0]==(sh?'5':'1') && s.seen.insert(c).second);
        string name,category,listed;
        if (sh) {
            category=segment(c);
            if (category!="LOF" && category!="REITs") continue;
            name=trim(row.at("f14").get<string>());
        } else {
            category=trim(row.at("jjlb").get<string>());
            if (category=="不动产基金") category="REITs";
            if (category!="ETF" && category!="LOF" && category!="REITs") continue;
            if (row.contains("ssrq") && !row.at("ssrq").is_null()) {
                listed=trim(row.at("ssrq").get<string>());
                if (listed=="--" || listed=="-") listed.clear();
                require(listed.empty() || iso_day(listed));
            }
            auto href=row.value("jjjcurl","");
            auto stock=href.find("stock=");
            if (stock!=string::npos) {
                auto pos=stock+6;
                require(href.substr(pos,6)==c &&
                    (href.size()==pos+6 || View("&'\" ").find(href[pos+6])!=View::npos));
            }
            auto p=href.find("name=");
            if (p!=string::npos) {
                p+=5;
                name=href.substr(p,href.find_first_of("&'\"",p)-p);
            }
        }
        if (name.find("货币")!=View::npos) continue;
        s.entries.emplace(c,Entry{category,name,listed});
    }
}

void list_exchange(SourceList& s,Context& ctx,const Job& j,bool sh) {
    int pages=1;
    for (int page=1;page<=pages;++page) {
        if (page>1) ctx.source.pause(sh?2500:300);
        if (page%4==1) ctx.heartbeat(j);
        ++s.batches;
        string raw;
        try {raw=ctx.fetch(j,sh?Feed::scan_sh:Feed::scan_sz,std::to_string(page),10000);}
        catch (const FeedError& e) {
            if (!sh || View(e.what())=="http_status" || View(e.what())=="deadline"
                || View(e.what())=="source_paused") throw;
            ctx.source.pause(1200);
            raw=ctx.fetch(j,Feed::scan_sh_alt,std::to_string(page),8000);
        }
        parse_page(s,sh,raw,j.day,page);
        pages=s.pages;
    }
    s.complete=s.seen.size()==std::size_t(s.expected) && s.has("LOF") && (sh || s.has("ETF"));
}

void probe_batch(SourceList& s,const string& text,const std::set<string>& symbols,Second now) {
    auto body=trim(text);
    require(body.ends_with(';') && body.find('=')!=View::npos);
    std::set<string> seen;
    for (auto expr:split(body,';')) {
        auto row=trim(expr);
        if (row.empty() || row=="v_pv_none_match=\"1\"" || row=="v_pv_none_match=\"\"") continue;
        require(row.starts_with("v_") && row.size()>=13 && row.substr(10,2)=="=\"" && row.back()=='"');
        auto sym=row.substr(2,8),c=sym.substr(2);
        require(symbols.contains(sym) && seen.insert(sym).second);
        if (row.size()==13) continue;
        auto fields=split(View(row).substr(12,row.size()-13),'~');
        require(fields.size()>37 && fields[2]==c);
        auto name=trim(fields[1]);
        require(!name.empty() && name.find("�")==View::npos);
        auto cat=classify(name,c);
        if (name.find("货币")!=View::npos || cat.empty()) continue;
        auto t=quote_time(fields[30]);
        QtTrade trade;
        try {trade=qt_trade(fields);} catch(const FeedError&) {++s.failed;continue;}
        require(t<=now);
        s.seen.insert(c);
        if (t>=now-14*86400 && second_of(t)!=at(9) && trade.lots && *trade.lots>0 &&
            trade.fen && *trade.fen>0)
            s.entries.emplace(c,Entry{cat,name,{}});
    }
}

void scan_active(SourceList& s,Context& ctx,const Job& j) {
    int consecutive=0;
    for (auto [start,end]:{std::pair{500000,590000},{150000,170000},{180000,190000}}) {
        for (int n=start;n<end;n+=400) {
            if (ctx.now()>=j.deadline || ctx.stopping() || consecutive>=3) return;
            if (s.batches%6==0) ctx.heartbeat(j);
            std::set<string> symbols;
            string key;
            for (int i=n;i<n+400;++i) {
                auto sym=market_symbol(std::to_string(i));
                symbols.insert(sym);
                if (!key.empty()) key+=',';
                key+=sym;
            }
            if (s.batches++) ctx.source.pause(120);
            try {
                auto raw=ctx.fetch(j,Feed::probe,key,8000);
                s.digests+=sha256(raw);
                probe_batch(s,decode_page(raw),symbols,ctx.now());
                consecutive=0;
            } catch (const FeedError& e) {
                ++s.failed; ++consecutive;
                if (View(e.what())=="http_status" || View(e.what())=="source_paused") return;
            } catch(const std::exception&) {++s.failed;++consecutive;}
        }
    }
    s.complete=s.batches==300 && s.failed==0 && std::any_of(s.entries.begin(),s.entries.end(),
        [](const auto& pair){return pair.first[0]=='5' && pair.second.category=="ETF";});
}
}

Outcome run_scan(Context& ctx,const Job& j) {
    if (ctx.now()<midnight(j.day)+at(8,30) || ctx.now()>=midnight(j.day)+at(8,55))
        throw FeedError("scan_window");
    Job fetch=j;
    fetch.deadline=std::min(j.deadline,midnight(j.day)+at(8,55))-6; // reserve time for the commit
    SourceList sz("szse"),sh("em_sse"),qt("qt");
    for (auto* s:{&sz,&sh}) {
        try {list_exchange(*s,ctx,fetch,s==&sh);}
        catch (const DbError&) {throw;}
        catch (const std::exception&) {s->complete=false;++s->failed;}
    }
    scan_active(qt,ctx,fetch);
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    limit_waits(db,2500,250);
    if (sz.complete && !sz.source_day.empty()) {
        const auto prior=db.exec("SELECT max(trade_date) prior FROM trade_calendar "
            "WHERE is_trading AND trade_date<$1::date",{j.day});
        if (!prior.maybe(0,"prior") || sz.source_day<prior.get(0,"prior")) {
            sz.complete=false;
            ++sz.failed;
        }
    }
    std::map<string,string> trusted;
    std::set<string> blocked;
    int rejected=0, written=0, priority=0;
    Json counts=Json::object();
    for (auto* s:{&sz,&sh,&qt}) {
        counts[s->id]={{"complete",s->complete},{"batches",s->batches},{"failed",s->failed},
                       {"recognized",s->entries.size()},{"digest",sha256(s->digests)},
                       {"source_day",s->source_day},{"seen",s->seen.size()},
                       {"expected",s->expected},{"page_size",s->page_size},{"pages",s->pages}};
        if (!s->complete) continue;
        for (auto& [c,v]:s->entries) {
            if (s==&qt) {
                if (trusted.contains(c) && trusted[c]!=v.category) {++rejected;blocked.insert(c);}
                if (c[0]!='5' || v.category!="ETF" || segment(c)!="ETF") continue;
            }
            trusted.emplace(c,v.category);
        }
    }
    Json input=Json::array();
    for (auto& [c,cat]:trusted) if (!blocked.contains(c)) {
        Json row{{"code",c},{"category",cat},{"source",c[0]=='1'?sz.id:cat=="ETF"?qt.id:sh.id}};
        if (c[0]=='1' && !sz.entries.at(c).listed.empty()) row["listed_on"]=sz.entries.at(c).listed;
        input.push_back(std::move(row));
    }
    auto returned=db.exec(R"(
        WITH additions AS (
          SELECT * FROM jsonb_to_recordset($1::jsonb) x(code text,category text,source text)
        ), ins AS (
          INSERT INTO fund_category(code,category)
            SELECT a.code,a.category FROM additions a LEFT JOIN fund_info f ON f.code=a.code
             WHERE coalesce(f.name,'') NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
               AND NOT EXISTS(SELECT FROM fund_category c WHERE c.code=a.code AND c.category IN ('ETF','LOF','REITs'))
            ORDER BY a.code ON CONFLICT DO NOTHING RETURNING code,category
        )
        INSERT INTO jkc_ingest_addition(day,code,category,source)
        SELECT $2,i.code,i.category,a.source FROM ins i JOIN additions a USING(code,category)
        RETURNING code,category
    )",{input.dump(),j.day});
    auto listing=db.exec(R"(
        INSERT INTO jkc_ingest_listing(code,listed_on,listing_source)
        SELECT a.code,a.listed_on,'szse' FROM jsonb_to_recordset($1::jsonb)
             a(code text,category text,source text,listed_on date)
        JOIN fund_category c ON c.code=a.code AND c.category=a.category
        WHERE a.source='szse' AND a.listed_on IS NOT NULL
        ORDER BY a.code
        ON CONFLICT(code) DO UPDATE SET listed_on=excluded.listed_on,
            listing_source='szse',observed_at=clock_timestamp()
        WHERE jkc_ingest_listing.listed_on IS NULL
    )",{input.dump()});
    counts["new_listings"]=listing.affected();
    auto conflicts=db.exec(R"(
        SELECT count(*) n FROM jsonb_to_recordset($1::jsonb)
            a(code text,category text,source text,listed_on date)
        JOIN fund_category c ON c.code=a.code AND c.category=a.category
        LEFT JOIN jkc_ingest_listing l ON a.code=l.code
        WHERE a.source='szse' AND a.listed_on IS NOT NULL AND a.listed_on IS DISTINCT FROM l.listed_on
    )",{input.dump()});
    counts["listing_conflicts"]=std::stoi(conflicts.get(0,"n"));
    rejected+=std::stoi(conflicts.get(0,"n"));
    written=static_cast<int>(returned.size());
    for (std::size_t i=0;i<returned.size();++i) priority+=returned.get(i,"category")!="REITs";
    auto conflict=db.exec(R"(
        SELECT count(*) n FROM jsonb_to_recordset($1::jsonb) a(code text,category text)
         JOIN fund_category c ON c.code=a.code AND c.category IN ('ETF','LOF','REITs') AND c.category<>a.category
    )",{input.dump()});
    rejected+=std::stoi(conflict.get(0,"n"));
    if (ctx.now()>=j.deadline || ctx.stopping()) throw FeedError("scan_timeout");
    fence(db,j,ctx.now());
    tx.commit();
    int sources=int(sz.complete)+int(sh.complete)+int(qt.complete);
    counts.update({{"written",written},{"priority",priority},{"rejected",rejected},{"source_failed",3-sources}});
    return {sources==3 && !rejected?"complete":(sources || written)?"partial":"failed",counts,false};
}
} // namespace jkc::ingest
