// All prices, responses and IDs here are synthetic. Quantities are lots.
// In particular 0 in a whole-wan column is not evidence of zero cash.
std::string test_wire(const std::string& code,std::string lots="1200",std::string wan="13",
                      std::string triple="",std::string price="1.1",std::string open="",
                      std::string high="",std::string low="") {
    std::vector<std::string> f(40);
    f[1]="test";f[2]=code;f[3]=price;f[4]="1";f[5]=open;f[6]=lots;
    f[30]="20241224150010";f[32]="10";f[33]=high;f[34]=low;f[35]=triple;f[37]=wan;
    auto wire="v_sh"+code+"=\"";
    for (std::size_t i=0;i<f.size();++i) wire+=(i?"~":"")+f[i];
    return wire+"\";";
}

void turnover_unit() {
    const std::string code="510099";
    const auto day=midnight("2024-12-24");
    auto row=[&](const std::string& lots,const std::string& wan,const std::string& triple="",
                 const std::string& price="1.1",const std::string& open="",
                 const std::string& high="",const std::string& low=""){
        return qt_rows(test_wire(code,lots,wan,triple,price,open,high,low),{code}).at(code);
    };
    auto rejected=[](const Json& q){return q.value("rejected",false) && !traded(q);};
    check(rejected(row("1200","-1")),"negative turnover");
    check(rejected(row("1200","0")),"large quote with zero turnover");
    check(rejected(row("","0")),"no lots with zero turnover");
    check(rejected(row("0","1")),"zero lots with positive turnover");
    check(rejected(row("1200","13","","1.1","","1.01","1.00")),"close higher than high");
    check(rejected(row("1200","13","","1.1","1.2","1.1","1.00")),"open higher than high");
    check(rejected(row("1200","13","","1.1","1.1","1.1","1.2")),"inverted range");
    check(rejected(row("1200","13","","1.1","0")),"zero open on positive trade");
    check(rejected(row("1200","13","","1.1","","","NaN")),"not finite low");
    check(rejected(row("1200","13","1.1/1201/132000")),"lot mismatch");
    check(rejected(row("1200","13","1.2/1200/132000")),"price mismatch");
    check(rejected(row("1200","12","1.1/1200/130000")),"yuan and wan one unit apart");
    check(rejected(row("99","0","0.9999/99/0","0.9999")),"measured zero not a rounded zero");
    check(rejected(row("99","0","","1")),"rounded bound exactly one wan");
    check(rejected(row("99","0","","0.9999","","1.0000")),"bound takes maximum price");
    auto small=row("99","0","","0.9999");
    check(traded(small) && small.at("realtime_amount").is_null() &&
          small.at("amount_source")=="qt_37_rounded_zero" && small.at("amount_37_wan")=="0",
          "small trade retained without manufacturing cash");
    auto missing=row("1200","--");
    check(traded(missing) && missing.at("amount_source")=="missing" && missing.at("realtime_amount").is_null(),
          "positive lots do not require turnover");
    auto exact=row("1200","13","1.1/1200/132001.09");
    check(traded(exact) && exact.at("realtime_amount")==132001.09 && exact.at("amount_source")=="qt_35_cny" &&
          exact.at("amount_35_cny")=="132001.09" && exact.at("amount_37_wan")=="13",
          "cash column comes from yuan triple, not rounded field");
    auto measured_small=row("5","0","1.1/5/550");
    check(traded(measured_small) && measured_small.at("realtime_amount")==550,
          "measured small cash wins over rounded zero");
    auto ref=row("0","0","0.000/0/0","1","0","0","0");
    check(!traded(ref) && ref.at("realtime_amount")==0 && ref.at("is_suspended").is_null() &&
          ref.at("suspension_status")=="unknown","reference price is neither a trade nor a suspension");
    auto unknown=row("","");
    check(!traded(unknown) && unknown.at("volume").is_null() && unknown.at("realtime_amount").is_null(),
          "missing both signals remains unknown");
    auto coarse=row("1200","13.200001");
    check(traded(coarse) && coarse.at("realtime_amount")==132000.01 &&
          coarse.at("amount_source")=="qt_37_wan","wan to yuan scale including a last cent");

    Job j;
    j.id=91;j.day=day_of(day);j.kind="realtime";j.slot=at(15);j.attempt=1;
    j.due=day+at(15,0,20);j.deadline=day+at(15,5);
    Roster r;
    std::string tape;
    for (int i=0;i<20;++i) {
        auto symbol=std::to_string(510100+i);
        r.all.insert(symbol);
        tape+=test_wire(symbol,"1200",i?"13":"0");
    }
    r.active=r.eligible=r.all;
    auto raw=qt_rows(tape,r.all);
    auto batch=review_quotes(j,r,raw,j.due,j.due);
    check(batch.accepted() && batch.quotes.size()==19 && !batch.quotes.contains("510100") &&
          batch.meta.at("received_active")==20 && batch.meta.at("tradable_active")==19 &&
          batch.meta.at("rejected")==1,"95 percent threshold isolates just the contradictory record");
    auto transition=[&](Json before,Json after) {
        auto old=batch.meta;
        old["generated_at"]=iso_time(j.due-1);
        old["requested"]=1;
        auto latest=batch;
        latest.quotes=Json{{code,after}};
        return prior_conflict(latest,Json{{code,before}},old);
    };
    check(transition(row("1200","13"),row("1200","13","1.1/1200/129999.01")).empty(),
          "more precise source may be below previous rounded cash");
    check(transition(row("1200","13"),row("1200","12","1.1/1200/120000"))=="closing_loss",
          "one whole unit decline remains a loss");
    check(transition(exact,row("1200","13","1.1/1200/132001.08"))=="closing_loss",
          "one cent same-unit decline remains a loss");
    auto legacy=small;
    legacy.erase("amount_source");
    legacy["realtime_amount"]=0;
    check(transition(legacy,small).empty(),"classifying old rounded zero as unknown is not a regression");
    auto inverted=exact;
    inverted["high"]=0.01;
    check(transition(inverted,missing).empty(),"old invalid turnover must not pin bad close");
    check(transition(exact,missing)=="closing_loss","loss of measured turnover retained");
    raw["510101"]["realtime_amount"]=-1;
    batch=review_quotes(j,r,raw,j.due,j.due);
    check(!batch.accepted() && batch.meta.at("rejected")==2 && batch.meta.at("expected")==20 &&
          batch.meta.at("received_active")==20,"recheck draft before publish without shrinking denominator");

    auto assets=parse_assets(test_wire("600001","1200","13","1.1/1200/132001.09")+
                             test_wire("600002","1200","0")+test_wire("600003","1200","")+
                             test_wire("600004","1200","13","","1.1","","1.01","1.0"),
                             {"sh600001","sh600002","sh600003","sh600004"},j.due);
    check(assets.size()==2 && assets.at("sh600001").closing.at("amount_35_cny")=="132001.09" &&
          assets.at("sh600003").closing.at("amount_source")=="missing",
          "asset eligibility shares raw quote check");

    auto em=[&](std::string fields){
        auto data=Json{{"code",code},{"market",1},{"klines",Json::array({"2024-12-24,"+fields})}};
        return history_observation(Json{{"rc",0},{"data",data}}.dump(),code,j.due,true).at("rows").at(0);
    };
    rejects([&]{em("1.0,1.1,1.2,1.0,1200,-1");},"negative fallback CNY");
    rejects([&]{em("1.0,1.1,1.2,1.0,0,0.001");},"never round a positive turnover to zero");
    rejects([&]{em("1.0,1.1,1.2,1.0,8888888888888888.05,123");},"fractional lot cannot round to integer");
    check(em("1.0,1.1,1.2,1.0,1200,132000.0900").at(6)==132000.09,"exact fallback CNY");
    rejects([&]{em("1.0,1.1,1.2,1.0,1,0");},"no small-exemption for Eastmoney CNY");
    rejects([&]{em("1.0,1.1,1.2,1.0,,0");},"K missing volume and reported zero cash");
    rejects([&]{em("1.0,1.1,1.2,1.0,0,1");},"K zero lots with positive cash");
    rejects([&]{em("1.0,1.1,1.01,1.0,1200,132000");},"K range check");
    check(em("1.0,1.1,1.2,1.0,1200,--").at(6).is_null(),"K missing cash retained");
    check(em(",1.1,,1.0,,132000").at(5).is_null(),"K independently dated without amount-derived volume");
    check(em(",1.1,,,1200,").at(1).is_null(),"K optional prices absent");
    auto qt=[&](Json bar) {
        Json doc={{"code",0},{"data",{{"sh510099",{{"day",Json::array({bar})}}}}}};
        return history_observation(doc.dump(),code,j.due).at("rows").at(0);
    };
    rejects([&]{qt({"2024-12-24","1.0","1.1","1.01","1.0","1200"});},"K Tencent range check");
    check(qt({"2024-12-24","1.0","1.1","1.2","1.0","1200"}).size()==6,
          "Tencent K does not manufacture an amount");
    check(qt({"2024-12-24",nullptr,"1.1","","--","--"}).at(5).is_null(),
          "Tencent independently dated missing quantity is not zero");
}

void turnover_database(Pool& pool,Pool& setup) {
    auto day=midnight("2024-12-24");
    auto db=pool.acquire();
    {
        auto fixture=setup.acquire();
        fixture.exec(R"(
            INSERT INTO fund_category(code,category)
            SELECT id::text,'ETF' FROM generate_series(512101,512122) id
        )");
        fixture.exec(R"(
            INSERT INTO fund_daily(code,trade_date,close,volume,amount,open,high,low,data_source)
            SELECT c,day::date,p,v,a,o,h,l,src FROM (VALUES
              ('512101',1.1000,1200,  -1,NULL,NULL,NULL,'tencent_kline'),
              ('512102',1.1000,1200,   0,NULL,NULL,NULL,'tencent_kline'),
              ('512103',1.1000,NULL,   0,NULL,NULL,NULL,'tencent_kline'),
              ('512104',1.1000,1200,NULL,NULL,1.01,1.00,'tencent_kline'),
              ('512105',1.1000,1200, 123,1.20,1.15,1.00,'tencent_kline'),
              ('512106',1.1000,1200, 123,NULL,1.10,1.20,'tencent_kline'),
              ('512107',1.1000,1200, 123,   0,NULL,NULL,'tencent_kline'),
              ('512108',1.1000,1200, 123,NULL,NULL,   0,'tencent_kline'),
              ('512109',1.1000,1200, 123,NULL,'NaN'::numeric,NULL,'tencent_kline'),
              ('512110',1.1000,1200,'NaN'::numeric,NULL,NULL,NULL,'tencent_kline'),
              ('512111',1.0000,  99,   0,NULL,NULL,NULL,'qt_close'),
              ('512112',0.9999,  99,   0,NULL,1.00,NULL,'tencent_kline'),
              ('512113',0.9999,  99,   0,NULL,NULL,NULL,'eastmoney_kline'),
              ('512114',1.1000,NULL,NULL,NULL,NULL,NULL,'qt_close'),
              ('512115',1.1000,   0, 123,NULL,NULL,NULL,'tencent_kline'),
              ('512116',1.1000,1200,NULL,NULL,NULL,NULL,'tencent_kline'),
              ('512117',1.1000,NULL,NULL,NULL,NULL,NULL,'tencent_kline'),
              ('512118',1.1000,NULL, 123,NULL,NULL,NULL,'eastmoney_kline'),
              ('512119',0.9999,  99,   0,NULL,NULL,NULL,'qt_close'),
              ('512120',0.9999,  99,   0,NULL,NULL,NULL,'tencent_kline'),
              ('512121',1.0000,1200, 123,1.00,1.00,1.00,'tencent_kline'),
              ('512122',1.1000,1200,NULL,1.00,1.10,1.00,'qt_close')
            ) f(c,p,v,a,o,h,l,src) CROSS JOIN (VALUES('2024-12-23'),('2024-12-24')) days(day)
        )");
    }
    Job nav;
    nav.id=202;nav.day=day_of(day);nav.kind="nav";nav.slot=at(8);
    nav.attempt=1;nav.due=day+nav.slot;nav.deadline=day+at(9,55);
    Json items=Json::array();
    std::vector<std::string> codes;
    for (int i=512101;i<=512122;++i) {
        codes.push_back(std::to_string(i));
        items.push_back({{"code",codes.back()},{"nav","1.0"},{"nav_date","2024-12-23"},
            {"purchase_status","unknown"},{"redeem_status","unknown"},{"nav_change_pct",nullptr},
            {"sha256",sha256("turnover")},{"observed_at",iso_time(nav.due+2)}});
    }
    auto dry=inspect_info(pool,"2024-12-23",codes);
    check(dry.at("priced_missing")==5,"prioritize missing names only for coherent positive lot records");
    Transaction tx(db);
    auto receipt=save_nav(db,nav,items);
    tx.commit();
    check(receipt.at("accepted")==22 && receipt.at("synced")==7,"nav survives price exclusion");
    check(db.exec(R"(
        SELECT FROM fund_daily WHERE code BETWEEN '512101' AND '512115' AND premium_rate IS NULL
           AND ((trade_date='2024-12-23' AND nav_date=trade_date AND nav=1) OR
                (trade_date='2024-12-24' AND nav_date IS NULL AND nav IS NULL))
    )").size()==30,"all 15 contradictory records unusable for premium and NAV sync");
    check(db.exec(R"(
        SELECT FROM fund_daily WHERE code BETWEEN '512116' AND '512122' AND nav=1 AND nav_date='2024-12-23'
            AND premium_rate=round((close-1)*100,4)
    )").size()==14,"retain absent amounts and independently dated bars");
    check(db.exec("SELECT FROM fund_daily WHERE code IN ('512119','512120') AND premium_rate=-0.01 AND amount=0")
          .size()==4,"legacy rounded figure untouched on disk");
    check(db.exec("SELECT FROM fund_daily WHERE code='512121' AND premium_rate=0").size()==2,
          "real at-par price retained");
    std::cout<<"turnover prior_conflicts=15 nav_saved=22 valid_sync=7 false_sync=0 true_par=1\n";
}
