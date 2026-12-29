struct AssetFixture : Source {
    std::string time="20261229150000";
    int calls=0;
    bool broken=false;
    bool precise=false;
    std::function<void()> after_read;
    std::string get(Feed f,std::string_view key,int) override {
        if (f!=Feed::assets) throw FeedError("unexpected");
        ++calls;
        std::string bytes;
        for (auto symbol:split(key,',')) {
            if (broken && symbol=="sh600002") continue;
            std::vector<std::string> fields(38);
            fields[1]="合成股票";fields[2]=symbol.substr(2);
            bool index=symbol=="sh000300";
            fields[3]=index?"1.01":"1.02"; fields[4]="1.00";
            fields[6]="5";fields[30]=time;fields[32]=index?"1.00":"2.00";
            fields[37]="1.234567";
            if (precise && symbol=="sh600001") {fields[35]="1.02/5/511.02";fields[37]="0";}
            bytes+="v_"+std::string(symbol)+"=\"";
            for (std::size_t n=0;n<fields.size();++n) bytes+=(n?"~":"")+fields[n];
            bytes+="\";\n";
        }
        if (after_read) after_read();
        return bytes;
    }
    void pause(int) override {}
};

void estimate_unit() {
    auto day=midnight("2026-12-29");
    AssetFixture f;
    auto bytes=f.get(Feed::assets,"sh600001,sh000300",100);
    auto t=day+at(15,1);
    auto quotes=parse_assets(bytes,{"sh600001","sh000300"},t);
    check(quotes.size()==2,"asset fields");
    check(quotes.at("sh000300").closing.is_null() &&
          quotes.at("sh600001").closing.at("ten_thousands")=="1.234567","no index collision in stock bars");
    f.time="20261229145959";
    auto preclose=parse_assets(f.get(Feed::assets,"sh600001",100),{"sh600001"},t);
    check(preclose.empty(),"pre-close cannot be promoted after the closing boundary");
    rejects([&]{parse_assets(bytes,{"sh600001"},t);},"unsolicited asset");
    rejects([&]{parse_assets(bytes+bytes,{"sh600001","sh000300"},t);},"duplicate asset");
    check(!current_asset("sh600001",day+at(11,30),day+at(13)),"lunch replay");
    check(current_asset("sh600001",day+at(11,30),day+at(12)),"last valid lunch");
    check(!current_asset("sh600001",day+at(16,14),day+at(17)),"post-close timestamp");
    check(current_asset("hk01001",day+at(16,0),day+at(17)),"Hong Kong hours");
    check(!current_asset("sh600001",t,t+86400),"previous day");
    Basis b{"510010","2026-09-30","2026-12-28","sh000300",false,1,{{"600001","a","sh600001",40}}};
    auto result=calculate_estimate(b,quotes);
    check(result && result->at("est_nav")==1.014 && result->at("holdings_contrib")==.8 &&
          result->at("index_contrib")==.6 && result->at("coverage")==100,"weighted estimate");
    b.positions.push_back({"600001","duplicate","sh600001",30});
    check(!calculate_estimate(b,quotes),"duplicate holding");
    b.positions.back()={"600002","b","sh600002",61};
    check(!calculate_estimate(b,quotes),"excess total");
    b.positions.back().weight=60;
    result=calculate_estimate(b,quotes);
    check(result && result->at("est_nav")==1.008 && result->at("coverage")==40 &&
          result->at("holding_details").at(1).at("change_pct").is_null(),"missing asset stays missing");
    quotes["sh600001"].change_pct=0;
    check(calculate_estimate(b,quotes)->at("est_change_pct")==0,"real flat quote");
    b.positions[0].weight=20;b.index="";
    check(!calculate_estimate(b,quotes),"low coverage");
    check(checkpoint(at(15))!=checkpoint(at(15,15)) && checkpoint(at(15,15))==checkpoint(at(15,55)),"hour gate");
}
void estimate_test(Pool& pool,Pool& setup,Second day) {
    AssetFixture src;
    src.precise=true;
    auto now=day+at(15,5);
    Context ctx{pool,src,[&]{return now;}};
    Queue q(pool);
    {
        auto db=setup.acquire();
        db.exec("UPDATE jkc_ingest_job SET state='ready' WHERE kind IN ('estimate','save_estimate') "
                "AND day='2026-12-29' AND slot>=54300");
        db.exec("UPDATE fund_daily SET nav=1,nav_date=trade_date,nav_type='confirmed',nav_source='lsjz' "
                "WHERE trade_date='2026-12-28' AND code IN ('510010','510011')");
        db.exec("UPDATE fund_info SET index_code='沪深300指数' WHERE code IN ('510010','510011')");
        db.exec("UPDATE fund_holdings SET report_date='2026-09-30',quarter='2026Q3',"
                "holdings=jsonb_build_array(jsonb_build_object('code',CASE WHEN code='510010' THEN '600001' ELSE '600002' END,"
                "'pct',CASE WHEN code='510010' THEN 40 ELSE 90 END,'name','test'))");
        db.exec("UPDATE fund_asset_map SET report_date='2026-09-30',weight=CASE WHEN fund_code='510010' THEN 40 ELSE 90 END,"
                "asset_code=CASE WHEN fund_code='510010' THEN '600001' ELSE '600002' END");
    }
    auto execute=[&](int slot) {
        now=day+slot;
        auto j=q.claim("estimate",now);
        check(j && j->slot==slot,"estimate claim");
        auto out=run_estimate(ctx,*j);
        q.finish(*j,now,out);
        return out;
    };
    auto first=execute(at(15,5));
    check(first.counts["count"]==2 && first.counts["saved"]==2,"estimate first slice");
    check(first.counts["assets_saved"]==1,"only known assets stored");
    {
        auto db=pool.acquire();
        check(db.exec(R"(
            SELECT FROM asset_daily a JOIN jkc_ingest_fact f ON f.code=a.code AND f.day=a.trade_date
             WHERE a.code='600001' AND a.trade_date='2026-12-29' AND a.volume=5 AND a.amount=511.02
               AND f.value->>'amount_source'='qt_35_cny'
               AND (f.value->>'original_amount_10000_CNY')::numeric=0
               AND (f.value->>'original_amount_CNY')::numeric=511.02
               AND a.close=1.02 AND a.change_pct=2 AND f.kind='asset_daily'
               AND f.source_at='2026-12-29T15:00:00+08:00' AND f.observed_at='2026-12-29T15:05:00+08:00'
        )").size()==1,"daily amount, volume and separate clocks");
    }
    src.broken=true;
    auto thin=execute(at(15,10));
    check(thin.counts["assets_saved"]==0,"asset no overwrites on replay");
    check(thin.state=="failed" && thin.retry && thin.counts["covered"]==1,"do not publish thinned batch");
    src.broken=false;
    {
        auto db=setup.acquire();
        check(db.exec("SELECT FROM jkc_ingest_estimate WHERE slot=54300").size()==1,"keep last generation");
        db.exec("UPDATE fund_holdings SET report_date='2026-09-01' WHERE code='510011'");
        db.exec("UPDATE fund_asset_map SET report_date='2026-09-01' WHERE fund_code='510011'");
    }
    auto stale=execute(at(15,15));
    check(stale.state=="failed" && stale.counts["covered"]==1,"old month-start map cannot revive");
    auto confirm=[&](std::string code) {
        auto db=pool.acquire();
        db.exec("INSERT INTO fund_daily(code,trade_date,nav_date,nav_type,nav,nav_source,suspension_status)"
                "VALUES ($1,'2026-12-29','2026-12-29','confirmed',1.019,'lsjz','unknown')"
                "ON CONFLICT(code,trade_date) DO UPDATE SET nav=1.019,nav_date=excluded.nav_date,"
                "nav_type='confirmed',nav_source='lsjz'",{code});
    };
    src.after_read=[&]{confirm("510011");};
    auto reclaimed=execute(at(15,20));
    check(reclaimed.state=="complete" && reclaimed.counts["saved"]==1 &&
          reclaimed.counts["confirmed"]==1,"post-fetch confirmation retires missing basis");
    src.after_read={};
    auto next=execute(at(15,25));
    check(next.state=="complete" && next.counts["saved"]==0,"one hourly slice across restarts");
    auto save=execute(at(16));
    int calls=src.calls;
    auto same=execute(at(16));
    check(save.counts["saved"]==1 && same.counts["saved"]==0 && same.counts["existing_slice"]==1 &&
          calls==src.calls,"16:00 independent job shares actual generation");
    confirm("510010");
    auto empty=execute(at(16,5));
    check(empty.state=="confirmed" && empty.counts["saved"]==0 && calls==src.calls,
          "all confirmed exempt with exact witness");
    auto db=pool.acquire();
    check(db.exec("SELECT FROM fund_est_nav WHERE est_nav=1.014 AND code='510010'").size()==3,"physical slice count");
    check(db.exec("SELECT FROM jkc_ingest_est_slot").size()==3,"slice receipt count");
    check(db.exec("SELECT FROM jkc_ingest_estimate WHERE data='{}'::jsonb AND meta->>'all_confirmed'='true'").size()==1,
          "retire stale generation");
}
