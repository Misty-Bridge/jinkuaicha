// Real job, lease, archive and task receipt, restricted to disposable PG.
#include <jkc/ingest/source.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>

namespace {
using namespace jkc;
using namespace jkc::ingest;
using namespace std::chrono_literals;

struct Offline final : Source {
    void pause(int) override {throw std::logic_error("unexpected_pause");}
    std::string get(Feed,std::string_view,int) override {throw std::logic_error("unexpected_feed");}
};

struct Runner {
    Pool workers{"",4};
    Pool control{"",1};
    Queue queue{workers};
    Offline offline;
    std::atomic<Second> clock{midnight("2024-12-24")+at(8,30)};
    Context ctx{workers,offline,[this]{return clock.load();}};
    Json report=Json::object();

    Job claim(int attempt) {
        auto task=queue.claim("archive",clock);
        if (!task || task->attempt!=attempt) throw std::runtime_error("expected_claim");
        return *task;
    }
    void readback(const std::string& key) {
        auto db=control.acquire();
        auto row=db.exec(R"SQL(
            SELECT jsonb_build_object(
             'revisions',(SELECT count(*) FROM jkc_archive_revision),
             'published',(SELECT count(*) FROM fund_daily WHERE trade_date='2024-12-23'
                         AND fetch_batch_id IS NOT NULL),
             'batches',(SELECT jsonb_agg(batch_id ORDER BY revision) FROM jkc_archive_revision),
             'attempts',(SELECT jsonb_agg(state ORDER BY attempt) FROM jkc_ingest_attempt),
             'state',(SELECT state FROM jkc_ingest_job WHERE kind='archive'),
             'owner',(SELECT attempt FROM jkc_ingest_job WHERE kind='archive'),
             'issues',(SELECT count(*) FROM jkc_ingest_issue WHERE resolved_at IS NULL),
             'receipt',(SELECT result->>'batch_id' FROM jkc_ingest_job WHERE kind='archive')
            ) AS report
        )SQL");
        report[key]=row.json(0,"report");
    }
    std::string try_old(const Job& old) {
        try {
            auto outcome=run_archive(ctx,old);
            return outcome.state;
        } catch(const std::exception&) { return "refused"; }
    }
    void restore(const Job& next) {
        Pool fresh("",3);
        Context retry{fresh,offline,[this]{return clock.load();}};
        auto out=run_archive(retry,next);
        if (!out.finalized || out.state!="complete") throw std::runtime_error("no_atomic_receipt");
        report["new_batch"]=next.batch_id();
    }
    void before_submit(const Job& old) {
        // No transaction held. The old worker is paused after claim; another process takes over.
        clock+=301;
        Queue restarted(workers);
        auto next=restarted.claim("archive",clock);
        if (!next || next->attempt!=2) throw std::runtime_error("claim_not_replaced");
        report["old_result"]=try_old(old);
        readback("before_restore");
        restore(*next);
    }
    void stalled_in_submit(const Job& old) {
        // Wait for a real SELECT to reach fund_daily after the lease and authority checks.
        // A locked worker excludes any concurrent SKIP LOCKED claim. On lease loss it must
        // roll back, including all prior changes in the same transaction.
        {
            auto db=control.acquire();
            Transaction barrier(db);
            db.exec("LOCK TABLE fund_daily IN ACCESS EXCLUSIVE MODE");
            auto delayed=std::async(std::launch::async,[&,old]{return try_old(old);});
            auto end=std::chrono::steady_clock::now()+1700ms;
            bool waiting=false;
            while (std::chrono::steady_clock::now()<end) {
                auto row=db.exec("SELECT FROM pg_locks WHERE relation='fund_daily'::regclass "
                                 "AND mode='AccessShareLock' AND NOT granted");
                if (!row.empty()) { waiting=true;break; }
                std::this_thread::sleep_for(3ms);
            }
            if (!waiting) {
                barrier.commit();
                delayed.wait();
                throw std::runtime_error("no_db_barrier");
            }
            report["reached_daily"]=true;
            clock+=301;
            auto next=queue.claim("archive",clock);
            report["reclaimed_while_locked"]=next.has_value();
            barrier.commit();
            report["old_result"]=delayed.get();
        }
        readback("before_restore");
        if (report.at("reclaimed_while_locked")==false) restore(claim(2));
    }
    void crash_at_receipt(const Job& old) {
        // A fixture trigger raises only at the task receipt, after observing daily writes
        // and the matching revision in the same PG transaction.
        report["old_result"]=try_old(old);
        readback("before_restore");
        clock+=301;
        restore(claim(2));
    }
    void done(const Job& old) {
        auto outcome=run_archive(ctx,old);
        if (!outcome.finalized) throw std::runtime_error("task_ack_still_pending");
        report["old_result"]=outcome.state;
        readback("before_restart");
        clock+=301;
        Pool fresh("",3);
        Queue recovered(fresh);
        report["reclaimed"]=recovered.claim("archive",clock).has_value();
    }
    void run(const std::string& mode) {
        if (mode=="bar") {
            // The producer commits a correction after the archive has taken
            // its snapshot, but before its first receipt becomes visible.
            auto db=workers.acquire();
            Transaction tx(db);
            db.exec(R"SQL(
                UPDATE fund_daily SET close=1.02,volume=57,amount=5814,
                    updated_at=clock_timestamp(),data_source='tencent_kline'
                 WHERE trade_date='2024-12-23' AND code='160009'
            )SQL");
            db.exec(R"SQL(
                INSERT INTO jkc_ingest_observation(day,code,market,source,unit,taken_at,sha256,sample)
                VALUES('2024-12-23','160009','SZ','tencent_kline','lot',
                       '2024-12-23T16:00:00+08:00',repeat('b',64),
                       '{"rows":[["2024-12-23",1,1.02,1.02,1,57]]}')
            )SQL");
            signal(db,"2024-12-23","160009","daily");
            tx.commit();
            return;
        }
        if (mode=="claim_retry") {
            claim(2);
            return;
        }
        if (mode=="early" || mode=="recheck") {
            queue.recheck(clock.load() - (mode=="early" ? 1 : 0));
            return;
        }
        auto old=claim(1);
        report["first"]=old.batch_id();
        if (mode=="reclaim") before_submit(old);
        else if (mode=="stalled") stalled_in_submit(old);
        else if (mode=="interrupted") crash_at_receipt(old);
        else if (mode=="done") done(old);
        else throw std::runtime_error("unknown_case");
        readback("after");
    }
};
}

int main(int argc,char** argv) {
    const auto* host=std::getenv("PGHOST");
    if (!host || !std::string_view(host).starts_with("/tmp/jkc-qa-") || argc!=2) return 2;
    try {
        Runner runner;
        runner.run(argv[1]);
        std::cout<<runner.report.dump()<<'\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"QA setup or run failure: "<<e.what()<<'\n';
        return 1;
    }
}
