#include "calendar.hpp"
#include <algorithm>
#include <array>
#include <gumbo.h>
#include <memory>

namespace jkc::calendar {
namespace {
using namespace std::chrono;
using std::string;
using View=std::string_view;
using std::array;
struct Html {
    string all,body,head;
    int nodes=0,body_count=0,head_count=0;
    bool sh;
    static void append(string& out,View text) {
        while (!text.empty()) {
            if (text.starts_with("\xc2\xa0")) text.remove_prefix(2);
            else if (text.starts_with("\xe3\x80\x80")) text.remove_prefix(3);
            else {
                if (static_cast<unsigned char>(text.front())>32) out.push_back(text.front());
                text.remove_prefix(1);
            }
        }
        require(out.size()<256*1024,"html_text_limit");
    }
    void walk(const GumboNode* n,int depth,bool content=false,bool header=false) {
        require(depth<96 && ++nodes<48000,"html_limit");
        if (n->type==GUMBO_NODE_TEXT) {
            View v=n->v.text.text;
            append(all,v);
            if (content) append(body,v);
            if (header) append(head,v);
            return;
        }
        if (n->type!=GUMBO_NODE_ELEMENT) return;
        const auto& e=n->v.element;
        if (e.tag==GUMBO_TAG_SCRIPT || e.tag==GUMBO_TAG_STYLE || e.tag==GUMBO_TAG_NOSCRIPT ||
            e.tag==GUMBO_TAG_TEMPLATE || e.tag==GUMBO_TAG_SVG || gumbo_get_attribute(&e.attributes,"hidden")) return;
        auto* classes=gumbo_get_attribute(&e.attributes,"class");
        if (classes) {
            string names=" "+string(classes->value)+" ";
            if (names.find(sh?" allZoom ":" des-content ")!=string::npos) {
                content=true;++body_count;
            }
            if (names.find(sh?" article-infor ":" des-header ")!=string::npos) {
                header=true;++head_count;
            }
        }
        for (std::size_t i=0;i<e.children.length;++i)
            walk(static_cast<const GumboNode*>(e.children.data[i]),depth+1,content,header);
    }
    explicit Html(View bytes,bool sse):sh(sse) {
        require(bytes.size()>=500 && bytes.size()<=524288 && bytes.find('\0')==bytes.npos,"html_size");
        auto options=kGumboDefaultOptions;
        options.max_errors=15;
        auto destroy=[&](GumboOutput* doc){gumbo_destroy_output(&options,doc);};
        auto root=std::unique_ptr<GumboOutput,decltype(destroy)>(
            gumbo_parse_with_options(&options,bytes.data(),bytes.size()),destroy);
        require(root && root->root,"invalid_html");
        walk(root->root,0);
        require(all.find("\xef\xbf\xbd")==string::npos,"html_encoding");
    }
};
struct Cursor {
    View rest;
    bool take(View v) {
        if (!rest.starts_with(v)) return false;
        rest.remove_prefix(v.size());return true;
    }
    void need(View v) {require(take(v),"holiday_syntax");}
    int decimal() {
        int n=0;
        while(!rest.empty() && rest.front()>='0' && rest.front()<='9') {
            n=n*10+rest.front()-'0';rest.remove_prefix(1);require(n<=31,"day_number");
        }
        require(n>0,"day_number");return n;
    }
    Day cn_date(int y) {
        constexpr array<View,7> labels={"一","二","三","四","五","六","日"};
        int m=decimal();need("月");int d=decimal();need("日（");
        auto day=as_day(y,m,d);
        require(take("星期") || take("周"),"weekday_missing");
        require(take(labels.at(weekday(day).iso_encoding()-1)),"weekday_mismatch");
        need("）");return day;
    }
    Day en_date(int y) {
        constexpr array<View,12> names={"January","February","March","April","May","June","July",
                                        "August","September","October","November","December"};
        constexpr array<View,7> labels={"Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"};
        int month=1;
        for (auto s:names) {if (take(s)) break;++month;}
        int d=decimal();auto date=as_day(y,month,d);
        need(d>=11 && d<=13?"th":d%10==1?"st":d%10==2?"nd":d%10==3?"rd":"th");
        need("(");need(labels.at(weekday(date).iso_encoding()-1));need(")");
        return date;
    }
};
struct Builder {
    int year;
    Year result;
    Day next;
    std::set<string> closed;
    explicit Builder(int y):year(y),next(as_day(y)){}
    void add(Day first,Day last,Day reopen) {
        require(first>=next && last>=first && last-first<days(16),"holiday_overlap");
        constexpr array<int,7> low={1,1,4,4,5,9,10},high={1,2,4,5,6,10,10};
        const auto index=result.reopens.size();
        const unsigned month=unsigned(year_month_day(first).month());
        require(index<7 && int(month)>=low[index] && int(month)<=high[index],"holiday_month");
        auto resume=last+days(1);
        while(weekday(resume).iso_encoding()>5)resume+=days(1);
        require(reopen==resume && reopen<as_day(year+1),"wrong_reopen");
        for (Day d=first;d<=last;d+=days(1))require(closed.insert(ymd(d)).second,"duplicate_date");
        require(result.reopens.insert(ymd(reopen)).second,"duplicate_reopen");
        next=reopen+days(1);
    }
    void weekend(Day day) {
        require(weekday(day).iso_encoding()>5 && !closed.contains(ymd(day)) &&
                result.weekend_closures.insert(ymd(day)).second,"weekend_conflict");
    }
    Year finish(std::size_t expected=7) {
        require(result.reopens.size()==expected,"incomplete_notice");
        // Only expand a baseline after the entire annual notice has parsed.
        for(Day d=as_day(year);d<as_day(year+1);d+=days(1)) {
            auto key=ymd(d);
            bool opened=weekday(d).iso_encoding()<=5 && !closed.contains(key);
            require(!result.reopens.contains(key) || opened,"reopen_closed");
            require(!result.weekend_closures.contains(key) || !opened,"weekend_open");
            result.days[key]=opened;
        }
        return result;
    }
};
View unique_at(View text,View pattern) {
    auto i=text.find(pattern);
    require(i!=text.npos && text.find(pattern,i+pattern.size())==text.npos,"notice_identity");
    return text.substr(i);
}
Year chinese(const Html& text,int y,bool sh,bool standing) {
    constexpr array<View,7> labels={"元旦：","春节：","清明节：","劳动节：","端午节：","中秋节：","国庆节："};
    constexpr array<View,7> ids={"（一）","（二）","（三）","（四）","（五）","（六）","（七）"};
    // A joint National Day and Mid-Autumn closure is one interval only
    // when the paired annual notices explicitly use that format.
    const bool combined=!standing && y==2025;
    const std::size_t count=combined?6:labels.size();
    auto year=std::to_string(y);
    if (!standing) {
        require(text.body_count==1 && text.head_count==1,"notice_structure");
        string title=sh?(y<=2026?"关于上海证券交易所"+year+"年部分节假日休市安排的通知":year+"年休市安排")
                       :"关于"+year+"年部分节假日休市安排的通知";
        require(text.all.find(title)!=string::npos,"notice_year");
        if (!sh || y<=2026) require(text.body.find(year+"年部分节假日休市安排")!=string::npos,"notice_year");
        else require(text.body.find(title)!=string::npos,"notice_year");
    } else require(sh && text.all.find(year+"年休市安排")!=string::npos,"notice_year");
    View article=standing?text.all:text.body;
    bool numbered=article.find("（一）元旦：")!=article.npos;
    auto first=unique_at(article,numbered?"（一）元旦：":"元旦：");
    auto intro=article.substr(0,std::size_t(first.data()-article.data()));
    if (combined) {
        require(numbered && intro.ends_with(sh?"一、休市安排：":"一、休市安排"),"notice_prefix");
        unique_at(intro,sh?"上证公告〔2024〕38号":"深证会〔2024〕413号");
        require(article.ends_with(sh?"上海证券交易所2024年12月23日":
                                       "深圳证券交易所2024年12月23日"),"notice_signature");
    } else if (numbered)require(intro.ends_with("一、休市安排"),"notice_prefix");
    else require(intro.ends_with(year+"年休市安排"),"notice_prefix");
    require(intro.find("日（")==intro.npos && intro.find("临时")==intro.npos &&
            intro.find("休市，")==intro.npos && intro.find("周末休市")==intro.npos &&
            intro.find("起照常开市")==intro.npos,"extra_holiday");
    Cursor c{first};
    Builder b(y);
    for (std::size_t k=0;k<count;++k) {
        if (numbered) c.need(ids[k]);
        const bool joint=combined && k==5;
        c.need(joint?View{"国庆节、中秋节："}:labels[k]);
        Day from=c.cn_date(y),to=from;
        if(c.take("至"))to=c.cn_date(y);
        if(joint)require(from==as_day(y,10,1) && to>from && to<as_day(y,11),"joint_closure");
        c.need("休市，");
        auto reopen=c.cn_date(y);
        c.need("起照常开市。");
        b.add(from,to,reopen);
        if (c.take("另外，")) {
            do { b.weekend(c.cn_date(y)); } while(c.take("、"));
            c.need("为周末休市。");
        }
    }
    require(!numbered || c.rest.starts_with("二、"),"notice_suffix");
    require(c.rest.find("起照常开市")==c.rest.npos && c.rest.find("周末休市")==c.rest.npos,"extra_holiday");
    // A rolling page includes unrelated announcement links after the schedule.
    auto tail=standing?c.rest.substr(0,c.rest.find("相关公告")):c.rest;
    require(tail.find("日（")==tail.npos && tail.find("休市")==tail.npos &&
            tail.find("临时")==tail.npos && tail.find("开市")==tail.npos,"extra_holiday");
    return b.finish(count);
}
Year english(const Html& text,int y) {
    constexpr array<View,7> labels={"1.NewYear","2.SpringFestival","3.QingmingFestival",
        "4.LabourDay","5.DragonBoatFestival","6.Mid-AutumnFestival","7.NationalDay"};
    auto title="StockMarketHolidaySchedule("+std::to_string(y)+")";
    auto article=unique_at(text.all,title);
    auto first=unique_at(article,labels[0]);
    require(first.data()==article.data()+title.size(),"notice_structure");
    Cursor c{first};
    Builder b(y);
    for (auto label:labels) {
        c.need(label);c.need(":Themarketwillclose");
        bool range=c.take("from");
        if (!range)c.need("on");
        Day from=c.en_date(y),to=from;
        if (range){c.need("to");to=c.en_date(y);}
        c.need("andresumetradingon");
        auto reopen=c.en_date(y);
        c.need(".");
        b.add(from,to,reopen);
    }
    c.need("*Themarketwillcloseonweekends.");
    require(c.rest.find("resumetrading")==c.rest.npos && c.rest.find("marketwillclose")==c.rest.npos,
            "extra_holiday");
    return b.finish();
}
}

Year parse(int year,bool sh,const Raw& input,bool standing) {
    require(year>=2025 && year<=2100 && input.url==official_url(standing?2028:year,sh),"source_identity");
    require(year!=2025 || !standing,"notice_mode");
    require(year<=2027 || standing,"notice_mode");
    Html html(input.body,sh);
    Json document_date=nullptr;
    if (!standing) {
        auto publication=annual_document_date(year,sh);
        unique_at(html.head,ymd(publication));
        require(local_day(input.fetched_ms)>=publication,"prepublication");
        document_date=ymd(publication);
    }
    auto result=(sh || !standing)?chinese(html,year,sh,standing):english(html,year);
    result.record={{"url",input.url},{"document_date",document_date},{"sha256",sha256(input.body)},
        {"fetched_ms",input.fetched_ms},{"calendar_sha256",sha256(result.days.dump())},
        {"reopens",result.reopens},{"explicit_weekends",result.weekend_closures},
        {"format",standing?(sh?"sse-rolling-cn":"szse-rolling-en"):"annual-notice-cn"}};
    return result;
}
Json reconcile(int y,const Raw& sse,const Raw& szse,Millis verified) {
    require(verified>=sse.fetched_ms && verified>=szse.fetched_ms,"verification_time");
    auto sh=parse(y,true,sse,y>2027),sz=parse(y,false,szse,y>2027);
    require(sh.days==sz.days && sh.reopens==sz.reopens,"calendar_disagreement");
    if (y<=2027)require(sh.weekend_closures==sz.weekend_closures,"weekend_disagreement");
    auto opened=std::count(sh.days.begin(),sh.days.end(),Json(true));
    Json doc={{"schema","cn.exchange.calendar.v1"},{"timezone","Asia/Shanghai"},{"year",y},
        {"scope","schedule"},{"reader","exchange-v1"},{"valid_from",ymd(as_day(y))},
        {"valid_until",ymd(as_day(y+1)-std::chrono::days(1))},{"open_days",opened},
        {"closed_days",int(sh.days.size())-int(opened)},{"days",sh.days},
        {"sources",{{"sse",sh.record},{"szse",sz.record}}},
        {"verified_ms",verified},{"usable_from_ms",verified}};
    doc["version"]=compute_version(doc);
    verify(doc,y,doc.at("version").get<std::string>(),verified);
    return doc;
}
} // namespace jkc::calendar
