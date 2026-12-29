// Included from takeover.cpp, after the fixture has registered a real v2 handoff.
// Market data and the PG wall-clock defaults are synthetic. All jobs, claims,
// calculation, receipts and carry-forward checks use the restricted writer.
struct ReleaseFeed final:Source {
    string stamp;
    int calls=0;
    string get(Feed type,View symbols,int budget) override {
        if ((type!=Feed::quote && type!=Feed::assets) || budget<1) throw FeedError("unexpected_feed");
        ++calls;
        string bytes;
        for (auto symbol:split(symbols,',')) {
            const bool index=symbol=="sh000300";
            std::vector<string> f(51);
            f[0]="1";f[1]="synthetic";f[2]=symbol.substr(2);
            f[3]=index?"1.01":"1.02";f[4]="1.00";f[5]=f[4];f[6]="100";f[30]=stamp;
            f[32]=index?"1.00":"2.00";f[33]=f[3];f[34]=f[4];f[37]=f[3];
            bytes+="v_"+string(symbol)+"=\"";
            for(std::size_t i=0;i<f.size();++i) bytes+=(i?"~":"")+f[i];
            bytes+="\";\n";
        }
        return bytes;
    }
    void pause(int) override {}
};

void publication_test(Connection& fixture,const string& role,const string& pin) {
    fixture.exec("INSERT INTO fund_category VALUES('510025','ETF'),('160025','LOF')");
    fixture.exec("INSERT INTO fund_info(code,name,market,index_code) "
                 "VALUES('510025','A','SH','沪深300指数'),('160025','B','SZ','沪深300指数')");
    auto daily=[&](const string& basis) {
        fixture.exec(R"(
          INSERT INTO fund_daily(code,trade_date,nav,nav_type,nav_date,nav_source,close,volume,data_source)
          SELECT code,$1::date,1,'confirmed',$1::date,'lsjz',1,100,'tencent_kline' FROM fund_category
        )",{basis});
    };
    daily("2026-12-29");
    fixture.exec(R"(
        INSERT INTO fund_holdings(code,quarter,report_date,holdings)
        SELECT code,'2026Q3','2026-09-30','[{"code":"600001","name":"A","pct":40}]'::jsonb
        FROM fund_category
    )");
    fixture.exec("INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) "
                 "SELECT code,'600001','2026-09-30',40 FROM fund_category");
    // Pre-ownership leftovers are not a cohort, a publishable quote or a
    // legitimate persisted slot, even if the business date matches.
    fixture.exec(R"(
       INSERT INTO jkc_ingest_estimate(day,slot,batch_id,generated_at,data,meta)
       VALUES ('2026-12-30',33900,'old','2026-12-30T09:25:03+08',
               '{"111111":{},"122222":{},"133333":{}}','{}')
    )");
    fixture.exec(R"(
       INSERT INTO jkc_ingest_quote(day,phase,batch_id,generated_at,quotes,meta)
       VALUES ('2026-12-30','intraday','old','2026-12-30T09:30:01+08','{"111111":{}}',
              '{"trade_date":"2026-12-30","phase":"intraday","batch_id":"old","expected":400,
                "generated_at":"2026-12-30T09:30:01+08","source_time":"2026-12-30T09:30:01+08",
                "oldest_time":"2026-12-30T09:30:01+08","count":1,"tradable_active":1}')
    )");
    // Only the test fixture controls the database clock for scheduled 2027
    // jobs. This makes the clock independent of the day a QA run starts.
    fixture.exec("CREATE FUNCTION test_publish_at() RETURNS trigger LANGUAGE plpgsql AS $body$ "
                 "BEGIN NEW.published_at:=NEW.generated_at+interval '0.2s'; RETURN NEW; END $body$");
    fixture.exec("CREATE TRIGGER test_stamp BEFORE INSERT OR UPDATE ON jkc_ingest_quote "
                 "FOR EACH ROW EXECUTE FUNCTION test_publish_at()");
    string before;
    for (const auto& [date_text,date_digits,basis]:
            std::vector<std::tuple<string,string,string>>{
            {"2026-12-30","20261230","2026-12-29"},
            {"2026-12-31","20261231","2026-12-30"},
            {"2027-01-04","20270104","2026-12-31"}}) {
        const bool first_day=before.empty();
        Pool leader(role,1),pool(role,2);
        auto epoch=enter_writer(leader);
        check(epoch!=before,"restart obtains a distinct epoch");
        before=epoch;
        auto start=midnight(date_text);
        Second time=start+at(9,30,6);
        require_cutover(leader,epoch,pin,time,false);
        Queue queue(pool,epoch,false);
        if (date_text=="2027-01-04") {
            for (auto closed:{"2027-01-01","2027-01-02","2027-01-03"}) {
                auto instant=midnight(closed)+at(9,30,6);
                queue.seed(instant);
                check(!queue.claim("realtime",instant) && !queue.claim("estimate",instant),
                      "no intraday work during New Year closure");
            }
        }
        queue.seed(time);
        ReleaseFeed source;
        source.stamp=date_digits+"093005";
        Context ctx{pool,source,[&]{return time;}};
        auto quote=queue.claim("realtime",time);
        check(quote && quote->day==date_text && quote->slot==at(9,30),"first live slot after cutover");
        auto real=run_realtime(ctx,*quote);
        check(real.state=="complete" && real.finalized && real.counts.at("published")==2,
              "unowned quote cannot block genuine release");
        queue.finish(*quote,time,real);
        auto est=queue.claim("estimate",time);
        check(est && est->day==date_text && est->slot==at(9,30),"first live estimate");
        if (first_day) {
            fixture.exec("ALTER TABLE jkc_ingest_attempt ADD CONSTRAINT inject_ack_failure "
                         "CHECK(state<>'complete') NOT VALID");
            bool failed=false;
            try {run_estimate(ctx,*est);} catch(const DbError& e){failed=e.sqlstate()=="23514";}
            fixture.exec("ALTER TABLE jkc_ingest_attempt DROP CONSTRAINT inject_ack_failure");
            check(failed,"fault after writing estimate but before attempt acknowledgment");
            check(fixture.exec("SELECT FROM jkc_ingest_estimate WHERE batch_id='old'").size()==1 &&
                  fixture.exec("SELECT FROM fund_est_nav").empty() &&
                  fixture.exec("SELECT FROM jkc_ingest_est_slot").empty() &&
                  fixture.exec("SELECT FROM jkc_ingest_attempt WHERE job_id=$1 AND state='running'",
                               {std::to_string(est->id)}).size()==1,"no partial estimate on lost receipt");
            fixture.exec("UPDATE jkc_ingest_attempt SET result=result||jsonb_build_object('cutover_sha256',repeat('0',64)) "
                         "WHERE job_id=$1",{std::to_string(est->id)});
            failed=false;
            try {run_estimate(ctx,*est);} catch(const std::runtime_error& e){failed=View(e.what())=="attempt_lost";}
            check(failed && fixture.exec("SELECT FROM fund_est_nav").empty(),"changed claim proof vetoes publication");
            fixture.exec("UPDATE jkc_ingest_attempt SET result=result||jsonb_build_object('cutover_sha256',$2::text) "
                         "WHERE job_id=$1",{std::to_string(est->id),pin});
        }

        auto generated=run_estimate(ctx,*est);
        check(generated.state=="complete" && generated.finalized &&
              generated.counts.at("published")==2 && generated.counts.at("required")==2,
              "rejected residual estimate cannot shrink or expand coverage");
        queue.finish(*est,time,generated);
        auto reader=pool.acquire();
        auto proof=[&](const Job& job,bool is_quote) {
            const string table=is_quote?"jkc_ingest_quote":"jkc_ingest_estimate";
            auto verified=reader.exec("SELECT p.meta FROM "+table+" p WHERE p.batch_id=$1"+
                prior_release(is_quote),{job.batch_id()});
            check(verified.size()==1,"actual publication satisfies release proof");
            auto both=reader.exec(R"(
                SELECT FROM jkc_ingest_job j JOIN jkc_ingest_attempt a
                  ON a.job_id=j.id AND a.attempt=j.attempt
                 WHERE j.id=$1 AND j.result=a.result AND j.state=a.state AND a.finished_at IS NOT NULL
                   AND j.result->>'writer_epoch'=$2 AND a.result->>'cutover_sha256'=$3
                   AND jsonb_typeof(j.result->'writer_epoch')='string'
                   AND jsonb_typeof(j.result->'cutover_sha256')='string'
            )",{std::to_string(job.id),epoch,pin});
            check(both.size()==1,"generation and digest are private receipt strings");
            auto meta=verified.json(0,"meta");
            check(!meta.contains("writer_epoch") && !meta.contains("cutover_sha256"),
                  "no internal proof in public generation");
            if(!is_quote) check(meta.at("nav_date")==basis,"last trading day NAV basis");
        };
        proof(*quote,true);proof(*est,false);
        if (first_day) {
            auto id=std::to_string(est->id);
            fixture.exec("UPDATE jkc_ingest_attempt SET result=result-'writer_epoch' WHERE job_id=$1",{id});
            check(reader.exec("SELECT FROM jkc_ingest_estimate p WHERE true"+prior_release(false)).empty(),
                  "differing result cannot carry forward");
            fixture.exec("UPDATE jkc_ingest_attempt a SET result=j.result FROM jkc_ingest_job j "
                         "WHERE a.job_id=j.id AND a.job_id=$1",{id});
            time=start+at(15,0,20);
            source.stamp=date_digits+"150000";
            auto close=queue.claim("realtime",time);
            check(close && close->slot==at(15),"first closing slot");
            auto closing=run_realtime(ctx,*close);
            check(closing.finalized && closing.state=="complete","owned close");
            proof(*close,true);
            time=start+at(15,15);
            auto zero=queue.claim("zero",time);
            check(zero && zero->slot==at(15,15),"first zero evidence slot");
            auto close_id=std::to_string(close->id);
            fixture.exec("UPDATE jkc_ingest_attempt SET result=result-'writer_epoch' WHERE job_id=$1",{close_id});
            bool rejected=false;
            try {run_zero(ctx,*zero);} catch(const FeedError& e){rejected=View(e.what())=="no_accepted_close";}
            check(rejected,"unproven closing batch cannot feed automatic zero evidence");
            fixture.exec("UPDATE jkc_ingest_attempt a SET result=j.result FROM jkc_ingest_job j "
                         "WHERE a.job_id=j.id AND a.job_id=$1",{close_id});
            auto none=run_zero(ctx,*zero);
            check(none.state=="complete" && none.counts.at("candidates")==0,
                  "positive owned close has no zero candidates");
            queue.finish(*zero,time,none);
            time=start+at(16);
            source.stamp=date_digits+"150000";
            auto save=queue.claim("estimate",time);
            check(save && save->slot==at(16) && save->kind=="save_estimate","16:00 save first");
            auto a=run_estimate(ctx,*save);
            check(a.finalized && a.state=="complete","16:00 committed with acknowledgment");
            const int calls=source.calls;
            auto repeated=queue.claim("estimate",time);
            check(repeated && repeated->slot==at(16) && repeated->kind=="estimate","16:00 sibling");
            auto b=run_estimate(ctx,*repeated);
            queue.finish(*repeated,time,b);
            check(b.counts.at("reused")==true && b.counts.at("published")==0 && calls==source.calls &&
                  reader.exec("SELECT FROM jkc_ingest_job WHERE id=$1 AND NOT(result ? 'cutover_sha256') "
                              "AND NOT(result ? 'writer_epoch')",{std::to_string(repeated->id)}).size()==1,
                  "reuse is not another owned publication");
            proof(*save,false);
        }
        daily(date_text);
        if (first_day) {
            time=start+at(16,5);
            auto retired=queue.claim("estimate",time);
            check(retired && retired->slot==at(16,5),"retire slot");
            auto outcome=run_estimate(ctx,*retired);
            check(outcome.finalized && outcome.state=="confirmed" && outcome.counts["published"]==0,
                  "all confirmed exempt and atomic");
            proof(*retired,false);
        }
    }
    check(fixture.exec("SELECT FROM jkc_ingest_job WHERE state='retained' AND "
                       "(result ? 'cutover_sha256' OR result ? 'writer_epoch')").empty(),"retained is not a release");
}
