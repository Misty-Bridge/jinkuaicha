#include "jkc/ingest/worker.hpp"
#include <algorithm>
#include <chrono>
#include <future>
#include <set>
#include <thread>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
using namespace std::chrono_literals;
const std::array<string,9> lanes = {"realtime","roster","estimate","archive","zero","nav","history","repair","catalog"};

Outcome execute(Context& ctx,const Job& j) {
    if (ctx.stopping()) throw FeedError("stopping");
    if (j.kind=="realtime") return run_realtime(ctx,j);
    if (j.kind=="roster") return run_roster(ctx,j);
    if (j.kind=="estimate" || j.kind=="save_estimate") return run_estimate(ctx,j);
    if (j.kind=="nav") return run_nav(ctx,j);
    if (j.kind=="history" || j.kind=="adjusted") return run_history(ctx,j);
    if (j.kind=="archive") return run_archive(ctx,j);
    if (j.kind=="zero") return run_zero(ctx,j);
    if (j.kind=="scan") return run_scan(ctx,j);
    if (j.kind=="info" || j.kind=="repair" || j.kind=="holdings") return run_info(ctx,j);
    if (j.kind=="maintenance") return run_maintenance(ctx,j);
    throw FeedError("unsupported_kind");
}
string reason(View code) {
    for (View literal:{"deadline","stopping","activity_window","invalid_roster","activity_baseline",
                      "history_window","zero_window","no_accepted_close","calendar_gap","calendar_hold","not_open",
                      "estimate_timeout","estimate_superseded","estimate_window","estimate_busy",
                      "evidence_budget","proof_conflict","estimate_slice_readback","zero_evidence",
                      "source_digest","realtime_readback","history_readback","adjusted_readback",
                      "timeout","source_paused","http_status","transport","scan_window","scan_timeout","close_changed",
                      "unsupported_kind","asset_readback","archive_not_due","archive_receipt_mismatch","archive_readback",
                      "inconsistent_complete","lease_lost","attempt_lost"})
        if (code==literal) return string(code);
    return "validation";
}
bool transient_db(const DbError& e) {
    const auto& code=e.sqlstate();
    return code!="42501" && code!="42P01" && code!="42703" && code!="23514";
}
Json safe_counts(const Json& result) {
    Json out=Json::object();
    for (auto key:{"n","count","requested","late_observations","late_failed_batches","failed","saved","published","valid","written",
                  "new","verified","empty","synced","missing","expected","accepted","reused",
                  "confirmed","superseded","history_only","failed_batches","written_rows",
                  "pending_info","price_saved","zero_saved","zero_volume","raw_skipped","raw_retained",
                  "unattempted","source_failed","covered","required","blocked_sources","rejected",
                  "same_day_priced","absent_categories","valid_active","tradable_active","fallback",
                  "calendar_missing","calendar_sync_failed","calendar_registered","calendar_inserted",
                  "slow_ok","partition_ok","partition_created","assets_saved","reason"}) {
        auto it=result.find(key);
        if (it==result.end()) continue;
        if (it->is_number_integer() || it->is_boolean()) out[key]=*it;
        else if (View(key)=="reason" && it->is_string()) out[key]=reason(it->get<string>());
    }
    return out;
}
Json error_event(View code) {
    return {{"event","ingest_v1"},{"state","error"},{"stage",code}};
}
}
void validate_writer(Pool& pool,bool archives) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    if (!archive_access(db,archives)) throw FeedError("writer_scope");
    auto access=db.exec(R"(
        SELECT current_setting('default_transaction_isolation')='read committed'
          AND has_column_privilege('public.job_log','finished_at','SELECT')
          AND NOT (r.rolsuper OR r.rolcreatedb OR r.rolcreaterole OR r.rolreplication OR r.rolbypassrls)
          AND NOT pg_has_role(current_user,d.datdba,'MEMBER')
          AND NOT EXISTS(SELECT FROM pg_class c WHERE c.relnamespace='public'::regnamespace
            AND c.relkind IN ('r','p','m','v') AND pg_has_role(current_user,c.relowner,'MEMBER'))
          AND has_table_privilege('jkc_ingest_job','SELECT') AND has_table_privilege('jkc_ingest_job','INSERT')
          AND has_column_privilege('jkc_ingest_attempt','result','UPDATE')
          AND has_column_privilege('jkc_ingest_recheck','claimed_at','UPDATE')
          AND has_column_privilege('jkc_ingest_recheck','detected_at','UPDATE')
          AND has_column_privilege('jkc_ingest_fact','available_at','UPDATE')
          AND has_column_privilege('jkc_ingest_observation','available_at','UPDATE')
          AND has_table_privilege('jkc_ingest_adjusted_check','INSERT')
          AND has_table_privilege('jkc_ingest_est_slot','INSERT')
          AND NOT has_any_column_privilege('jkc_ingest_original','UPDATE')
          AND NOT has_table_privilege('jkc_ingest_original','DELETE,TRUNCATE')
          AND has_table_privilege('jkc_ingest_original','INSERT')
          AND NOT current_setting('default_transaction_read_only')::boolean AND NOT pg_is_in_recovery()
          AND has_table_privilege('fund_daily','INSERT')
          AND has_column_privilege('fund_daily','fetch_batch_id','UPDATE') AS allowed
        FROM pg_roles r CROSS JOIN pg_database d WHERE r.rolname=current_user AND d.datname=current_database()
    )");
    if (access.size()!=1 || access.get(0,"allowed")!="t") throw FeedError("writer_scope");
    tx.commit();
}

Json execute_claim(Context& ctx,const Job& j) {
    auto started=std::chrono::steady_clock::now();
    Queue queue(ctx.pool);
    Outcome outcome{"failed",Json::object(),true};
    try {
        outcome=execute(ctx,j);
    } catch(const LegacyActive&) {
        throw;
    } catch(const WriterScope&) {
        throw;
    } catch(const WriterLost&) {
        throw;
    } catch(const DbError& e) {
        outcome.counts["reason"]="database";
        outcome.retry=transient_db(e);
    } catch(const std::runtime_error& e) {
        outcome.counts["reason"]=reason(e.what());
        if (View(e.what())=="source_paused") outcome.retry=false;
    } catch(const std::exception&) {
        outcome.counts["reason"]="invalid_input";
    }
    if (!outcome.finalized) queue.finish(j,ctx.now(),outcome);
    auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
    const auto state=outcome.retry && next_retry(j,ctx.now())?"retry":
        j.kind=="archive" && outcome.state!="complete" && outcome.state!="partial"?"manual":outcome.state;
    return {{"event","ingest_v1"},{"job",j.id},{"kind",j.kind},{"day",j.day},{"slot",j.slot},
            {"attempt",j.attempt},{"state",state},{"outcome",outcome.state},{"committed",true},
            {"elapsed_ms",ms},{"counts",safe_counts(outcome.counts)}};
}

std::string enter_writer(Pool& pool) {
    // Two session locks on one pooled backend. The first excludes another
    // writer. A fresh transaction id marks this particular ownership period.
    auto db=pool.acquire();
    auto row=db.exec(R"(
        SELECT txid_current() AS epoch WHERE NOT EXISTS(
              SELECT FROM pg_catalog.pg_locks WHERE locktype='advisory' AND granted
                AND database=(SELECT oid FROM pg_catalog.pg_database WHERE datname=current_database())
                AND classid=1246446381 AND objid=3 AND objsubid=2)
    )");
    if (row.empty() || db.exec("SELECT pg_try_advisory_lock(1246446381,3) ok").get(0,"ok")!="t")
        throw FeedError("writer_running");
    auto epoch=row.get(0,"epoch");
    try {
        if (db.exec("SELECT pg_try_advisory_lock(1246446382,($1::bigint%2147483647)::int) ok",
                    {epoch}).get(0,"ok")!="t") throw FeedError("writer_running");
    } catch (...) {
        db.exec("SELECT pg_advisory_unlock(1246446381,3)");
        throw;
    }
    return epoch;
}

WriterState probe_writer(Pool& pool,const std::string& epoch,bool archives) {
    if (epoch.empty()) return WriterState::lost;
    try {
        auto db=pool.acquire(150ms);
        return writer_current(db,epoch,archives)?WriterState::held:WriterState::lost;
    } catch(const LegacyActive&) {
        return WriterState::legacy;
    } catch(const WriterScope&) {
        return WriterState::scope;
    } catch(const DbError& e) {
        // 53300 includes the local bounded-pool acquire timeout. Neither a
        // pool stall nor a broken TCP session proves another holder exists.
        return e.sqlstate()=="53300"?WriterState::busy:WriterState::unknown;
    } catch(const std::exception&) { return WriterState::unknown; }
}

void supervise(Context& base,const ReceiptSink& sink,const string& epoch,bool archives) {
    std::atomic<bool> lost{false};
    // HTTP loops only read an expiring local authorization. A fresh query is
    // still mandatory at claim and inside every publishing transaction.
    auto tick=[] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    std::atomic<std::int64_t> receive_until{0};
    Context ctx{base.pool,base.source,base.now,[&]{return lost.load() || base.stopping();},
        [&]{return base.may_receive() && (epoch.empty() || tick()<receive_until.load());}};
    Queue queue(ctx.pool,epoch,archives);
    std::map<string,std::future<Json>> tasks;
    Second refresh=0, inspect=0;
    std::map<string,Second> next;
    unsigned errors=0,stalls=0;
    bool initialized=false;
    auto verify_at=std::chrono::steady_clock::now();
    auto disown=[&](View why="writer_lost") {
        if (!lost.exchange(true)) sink(error_event(why));
    };
    auto consume=[&](auto& task) {
        try {sink(task.get());}
        catch(const LegacyActive&) {disown("cutover_legacy_resumed");}
        catch(const WriterScope&) {disown("writer_scope");}
        catch(const WriterLost&) {disown();}
        catch(const std::exception&) {sink(error_event("unacknowledged"));}
    };
    auto hold=[&](View why) {
        if (!stalls || stalls%30==0) sink(error_event(why));
        stalls=std::min(301u,stalls+1);
        for (auto n=std::min(10u,stalls*2);n && !ctx.stopping();--n) std::this_thread::sleep_for(100ms);
        inspect=0;
    };
    while (!ctx.stopping()) {
        for (auto it=tasks.begin();it!=tasks.end();) {
            if (it->second.wait_for(0s)!=std::future_status::ready) {++it; continue;}
            consume(it->second);
            it=tasks.erase(it);
            inspect=0;
        }
        if (ctx.stopping()) break;
        if (!epoch.empty() && (!initialized || stalls || std::chrono::steady_clock::now()>=verify_at)) {
            const auto since=tick();
            const auto state=probe_writer(ctx.pool,epoch,archives);
            if (state==WriterState::legacy) {disown("cutover_legacy_resumed");break;}
            if (state==WriterState::scope) {disown("writer_scope");break;}
            if (state==WriterState::lost) {disown();break;}
            if (state!=WriterState::held || tick()>=since+2000) {
                receive_until.store(0);
                hold(state==WriterState::busy?"pool_busy":"writer_unknown");
                continue;
            }
            receive_until.store(since+2000);
            verify_at=std::chrono::steady_clock::now()+1s;
        }
        try {
            if (!initialized) {
                validate_writer(ctx.pool,archives);
                ctx.source.resume_limits(ctx.pool,ctx.now());
                queue.adopt(ctx.now());
                initialized=true;
            }
            const auto now=ctx.now();
            if (now>=refresh || now<refresh-60) {
                if (!queue.seed(now))sink(error_event("calendar_hold"));
                refresh=std::min(now+60,midnight(day_of(now))+86400);
                inspect=0;
            }
            if (now>=inspect) {
                queue.recheck(now);
                next=queue.wakeups();
                inspect=now+30;
            }
            for (const auto& lane:lanes) {
                auto it=next.find(lane);
                if (it==next.end() || it->second>now || tasks.contains(lane) || ctx.stopping()) continue;
                auto j=queue.claim(lane,ctx.now());
                if (!j) {it->second=now+2; continue;}
                // At a shared clock boundary give the quote window first access.
                tasks.emplace(lane,std::async(std::launch::async,[&ctx,job=*j]{return execute_claim(ctx,job);}));
            }
            errors=stalls=0;
        } catch (const LegacyActive&) {disown("cutover_legacy_resumed");break;}
          catch (const WriterScope&) {disown("writer_scope");break;}
          catch (const WriterLost&) {disown();break;}
          catch (const FeedError&) {throw;}
          catch (const DbError& e) {
            if (e.sqlstate()=="53300" || e.sqlstate()=="55P03") {hold("pool_busy");continue;}
            if (e.sqlstate()=="42501" || e.sqlstate()=="42P01" || e.sqlstate()=="42703") throw;
            hold("writer_unknown");continue;
        } catch(const std::exception&) {
            if (!errors || errors%10==0) sink(error_event("dispatch"));
            errors=std::min(60u,errors+1);
            inspect=0;
        }
        auto wake=std::min(refresh,inspect);
        for (auto& [lane,at]:next) if (!tasks.contains(lane)) wake=std::min(wake,at);
        auto pause=tasks.empty()?std::clamp<Second>((wake-ctx.now())*10,1,100):2;
        if (errors) pause=std::min(50u,10u<<std::min(5u,errors));
        if (!epoch.empty())pause=std::min<Second>(pause,10);
        for (Second i=0;i<pause && !ctx.stopping();++i) std::this_thread::sleep_for(100ms);
    }
    for (auto& [unused,task]:tasks) consume(task);
}
} // namespace jkc::ingest
