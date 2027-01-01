// The fixture connection creates synthetic records only. All reads, claims,
// signals and acknowledgements under test run as the production-style role.
void recovery(Pool& pool,Pool& setup,const std::string& isolated) {
    using std::string;
    const string friday="2024-12-20",holiday="2024-12-23",tuesday="2024-12-24";
    const auto tue=midnight(tuesday);
    auto status=[&]{return inspect_startup(pool,tuesday);};
    {
        auto db=pool.acquire();
        Transaction tx(db);
        db.exec("SET LOCAL statement_timeout='1800ms'");
        db.exec("SET LOCAL lock_timeout='120ms'");
        limit_waits(db,4000,500);
        check(db.exec("SELECT FROM pg_settings WHERE (name='statement_timeout' AND setting='1800') "
            "OR (name='lock_timeout' AND setting='120')").size()==2,"never relax stricter role limits");
        limit_waits(db,1200,75);
        check(db.exec("SELECT FROM pg_settings WHERE (name='statement_timeout' AND setting='1200') "
            "OR (name='lock_timeout' AND setting='75')").size()==2,"narrow local limits");
    }
    auto initial=status();
    check(initial["mode"]=="calendar_missing" && initial["schema_ok"]==true &&
         initial["can_start"]==false && initial["read_only"]==true,"provisioned but blank market");
    check(inspect_startup(setup,tuesday)["mode"]=="writer_scope","owner is not a worker");
    Queue q(pool);
    q.seed(tue);
    check(!q.claim("realtime",tue+at(9,30,5)),"no trading assumption on an unprovisioned calendar");
    {
        auto db=setup.acquire();
        db.exec("TRUNCATE jkc_ingest_attempt, jkc_ingest_job");
        db.exec(R"(
          INSERT INTO trade_calendar
          SELECT d::date,extract(isodow FROM d)<6 AND d::date<>'2024-12-23'
            FROM generate_series('2024-12-05'::date,'2024-12-25'::date,'1 day') d
        )");
        db.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2024-12-18','2024-12-31')");
    }
    auto warm=status();
    check(warm["mode"]=="warming" && warm["previous_trade"]==friday &&
          warm["archive_authorized"]==true && warm["market_ready"]==false,"five prior sessions over a long weekend");
    q.seed(midnight(holiday)+at(8,30));
    check(!q.claim("realtime",midnight(holiday)+at(10)),"explicit Monday holiday");
    check(!q.claim("archive",tue+at(8,31)),"no archive fanout without a roster witness");
    {
        auto db=setup.acquire();
        db.exec("INSERT INTO fund_category VALUES ('510001','ETF'),('510002','ETF'),('510003','ETF'),('160001','LOF')");
        db.exec("INSERT INTO fund_info(code,name,market) VALUES('510001','A','SH'),('510002','B','SH'),('510003','C','SH')");
        db.exec("INSERT INTO fund_daily(code,trade_date,close,volume,data_source) VALUES('510001',$1,1.112,100,'qt_close')",{friday});
        db.exec("INSERT INTO archive_daily(trade_date,due_at,state,run_id) VALUES($1,$1::date+1,'running','retiring')",{friday});
    }
    check(status()["mode"]=="legacy_busy","legacy archive in flight stops startup");
    struct Refusal : Source {
        int requests=0;
        std::string get(Feed,std::string_view,int) override {
            ++requests;
            if (requests==1) throw FeedError("source_paused",7200);
            return "ok";
        }
        void pause(int) override {}
    };
    auto moment=tue;
    Job witness; witness.deadline=moment+86400;
    Refusal rate;
    Context access{pool,rate,[&]{return moment;}};
    rejects([&]{access.fetch(witness,Feed::scan_sh,"1");},"provider refusal");
    rejects([&]{access.fetch(witness,Feed::scan_sh_alt,"1");},"no alternate hostname on denial");
    rejects([&]{access.fetch(witness,Feed::nav,"510001");},"no access via another product");
    check(rate.requests==1 && access.fetch(witness,Feed::quote,"sh510001")=="ok","unaffected provider isolated");
    Refusal restarted;
    restarted.resume_limits(pool,moment);
    check(restarted.blocked(Feed::fee,moment+7199) && !restarted.blocked(Feed::fee,moment+7200),
          "Retry-After survives process exit");
    check(!restarted.blocked(Feed::verify_sz,moment) && !restarted.blocked(Feed::verify_sh,moment),
          "official exchanges independent");
    {
        auto db=setup.acquire();
        db.exec(R"(
            UPDATE archive_daily SET state='manual',expected=2,saved=1,updated_at=clock_timestamp()-interval '1 hour',
              receipt='{"expected":2,"saved":1,"codes":["510001"],"missing_codes":["510002"],
                        "zero_codes":[],"pending_info_codes":[],"excluded":{}}'
        )");
        db.exec("DELETE FROM trade_calendar WHERE trade_date='2024-12-22'");
    }
    check(status()["calendar_ok"]==false && status()["market_ready"]==false,"holiday gap detected");
    auto opening=tue+at(9,10);
    q.seed(opening);
    auto missing_calendar=q.claim("roster",opening);
    check(missing_calendar.has_value(),"roster health may inspect a gapped calendar");
    Context no_clock{pool,rate,[&]{return opening;}};
    rejects([&]{run_roster(no_clock,*missing_calendar);},"no active roster over an unverified holiday");
    q.finish(*missing_calendar,opening,{"failed"});
    {
        auto db=setup.acquire();
        check(db.exec("SELECT FROM jkc_ingest_roster WHERE day='2024-12-24'").empty(),
             "no fabricated next-session witness");
    }
    {
        auto db=setup.acquire();
        db.exec("INSERT INTO trade_calendar VALUES('2024-12-22',false)");
        db.exec("INSERT INTO jkc_ingest_roster(day,code,category) SELECT $1,code,category FROM fund_category",{friday});
    }
    auto ready=status();
    check(ready["mode"]=="ready" && ready["previous_trade"]==friday &&
          ready["etf"]==3 && ready["lof"]==1 && ready["can_start"]==true,"legacy data readiness");
    std::string claim;
    {
        Pool incumbent(isolated,2);
        claim=enter_writer(incumbent);
        check(probe_writer(incumbent,claim)==WriterState::held,"session lease remains on the existing pool");
        check(status()["mode"]=="writer_running","live writer is visible before handover");
        rejects([&]{enter_writer(pool);},"second process may not start");
        rejects([&]{enter_writer(incumbent);},"same process may not stack advisory locks");
    }
    check(probe_writer(pool,claim)==WriterState::lost && status()["can_start"]==true,"OS exit releases the runner guard");
    auto now=tue+at(8,32);
    auto quiet=[&](const char* label) {
        Queue restart(pool);
        restart.seed(now);
        restart.recheck(now);
        check(!restart.claim("archive",now),label);
        ++now;
    };
    quiet("manual and witnessed does not imply retry");
    auto bar=[&](string code,string source,string price,string vol,string status,bool witnessed=false) {
        auto db=pool.acquire();
        Transaction tx(db);
        if (witnessed) {
            Json body={{"code",0},{"data",Json::object()}};
            body["data"]["sh"+code]["day"]=Json::array({Json::array({friday,price,price,price,price,vol})});
            const auto raw=body.dump();
            auto observation=history_observation(raw,code,now);
            store_original(db,observation,raw);
            store_observation(db,observation);
        }
        db.exec(R"(
           INSERT INTO fund_daily(code,trade_date,close,volume,data_source,suspension_status,updated_at)
             VALUES($1,$2,$3,$4,$5,$6,clock_timestamp())
           ON CONFLICT(code,trade_date) DO UPDATE SET close=excluded.close,volume=excluded.volume,
                data_source=excluded.data_source,suspension_status=excluded.suspension_status,updated_at=clock_timestamp()
        )",{code,friday,price,vol,source,status});
        signal(db,friday,code,"daily");
        tx.commit();
    };
    bar("510003","tencent_kline","1.112","100","trading");
    quiet("unrelated late trade does not reopen a manual gap");
    {
        auto db=setup.acquire();
        db.exec(R"(
            INSERT INTO fund_daily(code,trade_date,nav,nav_date,nav_type,nav_source)
            VALUES('510002',$1,1.2345,$1,'confirmed','lsjz')
        )",{friday});
    }
    quiet("lsjz with a historical trading default does not create a price");
    bar("510002","tencent_kline","0","100","trading");quiet("zero price");
    bar("510002","tencent_kline","1.223","0","unknown");quiet("zero volume");
    bar("510002","tencent_kline","1.223","100","suspended");quiet("explicit halt");
    bar("510002","fallback","1.223","100","trading");quiet("stale fallback");
    {
        auto db=setup.acquire();
        db.exec("UPDATE fund_daily SET data_source='tencent_kline' WHERE code='510002'");
    }
    quiet("a clock-only touch with no new witness does not reopen");
    bar("510002","tencent_kline","1.224","101","trading");
    quiet("no authenticated observation for an otherwise valid daily notification");
    now=tue+at(20,30); // Dated Friday correction collected after Tuesday close.
    bar("510002","tencent_kline","1.224","101","trading",true);
    q.recheck(now);
    auto repair=q.claim("archive",now);
    check(repair && repair->day==friday && repair->attempt==1,"fresh dated trade rechecks only that day");
    q.finish(*repair,++now,{"partial",{{"missing",1}},false});
    quiet("no timer loop after a committed partial");
    {
        auto db=setup.acquire();
        db.exec(R"(
            INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,evidence_hash,state,expected,price_saved,saved,receipt)
            VALUES($1,1,'frozen',repeat('0',64),repeat('1',64),'complete',20,19,20,
                '{"verified":true,"expected":20,"saved":20,"price_saved":19,
                  "codes":["510001","510002","510003","510004","510005","510006","510007","510008","510009","510010",
                           "510011","510012","510013","510014","510015","510016","510017","510018","510019","510020"],
                  "missing_codes":[],"pending_info":[],"zero_codes":["510003"],
                  "zero_evidence":{"510003":{"batch_id":"frozen","code":"510003"}}}')
        )",{friday});
        db.exec("UPDATE jkc_ingest_job SET state='complete' WHERE day=$1 AND kind='archive'",{friday});
    }
    bar("510002","tencent_kline","1.225","105","trading",true);
    quiet("stale legacy receipt cannot override a completed revision");
    bar("510003","tencent_kline","1.23","105","trading");
    quiet("no correction of a verified zero by an unwitnessed daily notification");
    bar("510003","tencent_kline","1.23","105","trading",true);
    q.recheck(now);
    auto correction=q.claim("archive",now);
    check(correction && correction->attempt==2,"fresh trade corrects a previously verified zero");
    q.finish(*correction,++now,{"complete"});
    quiet("correction consumed only once");
    {
        auto db=setup.acquire();
        db.exec("REVOKE UPDATE(claimed_at) ON jkc_ingest_recheck FROM test_ingest");
    }
    check(status()["mode"]=="permissions" && status()["can_start"]==false,"missing column privilege blocks startup");
    {
        auto db=setup.acquire();
        db.exec("GRANT UPDATE(claimed_at) ON jkc_ingest_recheck TO test_ingest");
        db.exec("ALTER TABLE fund_daily DROP COLUMN fetch_batch_id");
    }
    check(status()["mode"]=="incompatible","schema drift is visible before any writes");
}
