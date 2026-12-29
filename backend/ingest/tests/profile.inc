// Same endpoint, two different products. Incorrect identity must not let a
// different fund's multi-tier charge schedule or constituents through.
struct ProfileTape final : Source {
    std::string get(Feed feed,std::string_view key,int) override {
        auto id=key=="510032"?"510035":std::string(key);
        if (feed==Feed::fee) {
            auto header="<title>测试("+id+")基金费率 _ 基金档案</title>";
            return header+"<table><tr><td>申购状态</td><td>开放申购</td></tr>"
                "<tr><td>日累计申购限额</td><td>2万元</td></tr></table>"
                "申购费率<table><tbody><tr><td>小于10万元</td><td>0.12%</td></tr>"
                "<tr><td>10万元以上</td><td>每笔10元</td></tr></tbody></table>"
                "赎回费率<table><tbody><tr><td>0.3500%</td></tr></tbody></table>";
        }
        if (feed==Feed::holdings) {
            auto title="var apidata={content:\"<a href='https://fund.eastmoney.com/"+id+
                ".html'>合成</a>2024年3季度股票投资明细";
            if (key=="510033") return title+"本报告期末未持有股票\",arryear:[]}";
            return title+"<table><tr><td>1</td><td>600002</td><td>样本</td>"
                "<td>0</td><td>0</td><td>0</td><td>1.75%</td></tr></table>\",arryear:[]}";
        }
        throw FeedError("unexpected");
    }
    void pause(int) override {}
};

void profile_history(Pool& pool,Pool& setup) {
    const auto day=midnight("2024-12-24");
    const auto now=day+at(9,0,2);
    ProfileTape wire;
    Context ctx{pool,wire,[&]{return now;}};
    Queue queue(pool);
    {
        auto db=setup.acquire();
        db.exec("INSERT INTO fund_category VALUES ('510031','ETF'),('510032','ETF'),('510033','ETF')");
        db.exec("INSERT INTO fund_info(code,name,market) SELECT code,'样本','SH' FROM fund_category");
        db.exec(R"(
             INSERT INTO fund_fee(code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,fetched_at)
             SELECT code,0.1,0.15,1000,'suspended',
               CASE WHEN code='510033' THEN '2024-12-24T09:00:04+08:00'::timestamptz
                    ELSE '2024-12-20T09:00:04+08:00'::timestamptz END FROM fund_category
        )");
        db.exec("INSERT INTO fund_holdings(code,quarter,report_date) SELECT code,'2024Q2','2024-06-30' FROM fund_category");
        db.exec("INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) "
                "SELECT code,'600001','2024-06-30',4 FROM fund_category");
        db.exec("INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) "
                "SELECT code,'600003','2024-09-30',2 FROM fund_category");
        db.exec("INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget) VALUES "
            "('info','2024-12-24',32400,'2024-12-24T09:00:00+08:00','2024-12-24T12:00:00+08:00',3)");
    }
    auto job=queue.claim("catalog",now);
    check(job && job->kind=="info","profile migration started");
    auto r=run_info(ctx,*job);
    queue.finish(*job,now,r);
    auto db=pool.acquire();
    auto audit=db.exec(R"(
        SELECT (SELECT count(*) FROM fund_asset_map WHERE report_date='2024-06-30') prior_maps,
          (SELECT count(*) FROM fund_fee WHERE code='510031' AND purchase_fee_rate IS NOT NULL) stale_rate,
          (SELECT count(*) FROM fund_holdings WHERE code='510032' AND report_date='2024-09-30') wrong_fund,
          (SELECT count(*) FROM fund_fee WHERE code='510033' AND purchase_status='open') stale_status
    )");
    std::cout<<"profile_migration prior_maps="<<audit.get(0,"prior_maps")
             <<" stale_rate="<<audit.get(0,"stale_rate")<<" wrong_fund="<<audit.get(0,"wrong_fund")
             <<" stale_status="<<audit.get(0,"stale_status")<<'\n';
    check(audit.get(0,"prior_maps")=="3","preserve earlier portfolio mappings");
    check(audit.get(0,"stale_rate")=="0","never use a stale uniform fee after a tiered announcement");
    check(audit.get(0,"wrong_fund")=="0","wrong product holdings rejected");
    check(audit.get(0,"stale_status")=="0","a delayed fee page cannot reopen a newer suspended status");
    check(r.state=="partial" && r.counts.at("failed")==1,"wrong product remains a retryable gap");
    check(db.exec("SELECT FROM fund_fee WHERE code='510031' AND redemption_fee_rate=0.35 "
                  "AND purchase_limit=20000 AND purchase_status='open'").size()==1,"independent fee direction");
    check(db.exec("SELECT FROM fund_fee WHERE code='510032' AND redemption_fee_rate=0.15 AND "
                  "purchase_fee_rate=0.1 AND purchase_limit=1000").size()==1,"wrong product fee unchanged");
    check(db.exec("SELECT FROM jkc_ingest_fact WHERE kind='fee_before' AND code='510031' AND "
                  "(value->>'purchase_fee_rate')::numeric=0.1 AND quality='missing' AND "
                  "digest=encode(sha256(convert_to(value::text,'UTF8')),'hex')").size()==1,
          "retain the previous charge as a reversible unverified snapshot");
    check(db.exec("SELECT FROM jkc_ingest_fact WHERE kind='fee' AND code='510031' AND "
                  "(value->'purchase_fee_terms'->1->>'per_order_cny')::numeric=10").size()==1,"fee tiers retained");
    check(db.exec("SELECT FROM fund_asset_map WHERE report_date='2024-09-30' AND asset_code='600003' "
                  "AND fund_code IN ('510031','510033')").empty(),"reconcile current report only");
    check(db.exec("SELECT FROM fund_asset_map WHERE report_date='2024-09-30' AND asset_code='600002' "
                  "AND weight=1.75 AND fund_code='510031'").size()==1,"new portfolio stored");

    // Existing mixed legacy rows may contain invalid volumes and copied prices.
    // Check the NAV day, sync target and future-dated rows independently.
    db.exec(R"(
        INSERT INTO fund_daily(code,trade_date,close,volume,data_source,suspension_status)
        SELECT code,day::date,1.1,v,src,state FROM (VALUES
            ('511001',-1,'tencent_kline','trading'),('511002',NULL,' QT_CLOSE ','unknown'),
            ('511003',0,'tencent_kline','unknown'),('511004',10,' Fallback ','trading'),
            ('511005',10,'tencent_qfq','trading'),('511006',10,'adjusted','trading'),
            ('511007',10,'tencent_kline','suspended'),('511008',10,'verified_zero','unknown'),
            ('511009',NULL,'tencent_kline','unknown'),('511010',10,'qt_close','trading')
        ) f(code,v,src,state) CROSS JOIN (VALUES('2024-12-23'),('2024-12-24'),('2024-12-25')) days(day)
    )");
    Job nav;
    nav.id=200;nav.day=day_of(now);nav.kind="nav";nav.slot=at(8);
    nav.attempt=1;nav.due=day+nav.slot;nav.deadline=day+at(9,55);
    Json data=Json::array();
    for (int n=1;n<=10;++n)
        data.push_back({{"code",std::to_string(511000+n)},{"nav","1.0"},{"nav_date","2024-12-23"},
                {"purchase_status","unknown"},{"redeem_status","unknown"},{"nav_change_pct",nullptr},
                {"sha256",sha256("test")},{"observed_at",iso_time(now)}});
    Transaction tx(db);
    auto receipt=save_nav(db,nav,data);
    tx.commit();
    check(receipt.at("accepted")==10 && receipt.at("synced")==2,"only actual unadjusted quotes may receive NAV");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date='2024-12-23' AND nav_date=trade_date AND "
                  "code BETWEEN '511001' AND '511008' AND premium_rate IS NULL").size()==8,
          "unusable prices do not discard official NAV or generate a premium");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date='2024-12-24' AND nav_date='2024-12-23' AND "
                  "code IN ('511009','511010') AND premium_rate=10").size()==2,
          "missing volume for a K-line and positive volume for a quote remain usable");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date='2024-12-25' AND nav IS NOT NULL").empty(),
          "no alignment into the future");
}
