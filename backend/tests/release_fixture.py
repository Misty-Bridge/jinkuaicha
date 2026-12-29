"""Build a signed-off synthetic closing lot, with no online source or account data."""
from fixtures import TUE, MON, sql_json


CLOSE_BATCH = "jkc-1-1"


def release_close(db, batch):
    """Install only the projections needed for a first public quote in a fresh PG."""
    from market_http import service_grants
    assert batch["meta"]["batch_id"] == CLOSE_BATCH
    assert all(row["batch_id"] == CLOSE_BATCH for row in batch["quotes"].values())
    db.schema("ingest/worker.sql")
    # A market-only checkout may predate the ingestion writer handoff.
    # This fixture represents the operator receipt, never a runtime migration.
    db.sql("""CREATE TABLE IF NOT EXISTS public.jkc_ingest_cutover(
        singleton boolean PRIMARY KEY, cutover_day date, stopped_at timestamptz,
        checked_at timestamptz, imported_at timestamptz, expires_at timestamptz,
        previous_day date, previous_state text, packet_sha256 text, plan_sha256 text,
        legacy_sha256 text, slots jsonb, legacy_log_id bigint
    )""")
    db.schema("storage/market-release.sql")
    service_grants(db, "postgres", "market", "qa_reader")
    assert db.sql("""
        SELECT has_table_privilege('public.jkc_market_release','SELECT'),
          count(*) FROM pg_class WHERE relnamespace='public'::regnamespace
            AND relname LIKE 'jkc_ingest_%' AND relkind='r' AND has_any_column_privilege(oid,'SELECT')
    """, user="qa_reader") == "t|0"
    db.sql(f"""
        BEGIN;
        INSERT INTO jkc_ingest_cutover(singleton,cutover_day,stopped_at,checked_at,imported_at,expires_at,
          previous_day,previous_state,packet_sha256,plan_sha256,legacy_sha256,slots,legacy_log_id)
        VALUES (true,'{TUE}','{TUE} 09:01:00+08','{TUE} 09:01:01+08','{TUE} 09:01:01.25+08',
          '{TUE} 09:04:00+08','{MON}','complete',repeat('a',64),repeat('b',64),repeat('c',64),'[]',0);
        INSERT INTO jkc_ingest_quote(day,phase,batch_id,generated_at,published_at,quotes,meta)
        VALUES ('{TUE}','closing','{CLOSE_BATCH}','{TUE} 15:05:04+08','{TUE} 15:05:04.25+08',
          {sql_json(batch["quotes"])},{sql_json(batch["meta"])});
        INSERT INTO jkc_ingest_job(id,day,kind,slot,due_at,deadline,state,attempt,budget,result,updated_at)
        OVERRIDING SYSTEM VALUE
        SELECT 1,day,'realtime',54300,'{TUE} 15:05:00+08','{TUE} 15:10:00+08','partial',1,3,
            meta || jsonb_build_object('published',{len(batch["quotes"])},
                    'writer_epoch','1234','cutover_sha256',repeat('a',64)),generated_at
          FROM public.jkc_ingest_quote WHERE batch_id='{CLOSE_BATCH}';
        INSERT INTO jkc_ingest_attempt(job_id,attempt,started_at,finished_at,state,result)
          SELECT id,attempt,due_at,updated_at,state,result FROM jkc_ingest_job WHERE id=1;
        COMMIT;
    """)
    assert db.sql("SELECT batch_id FROM public.jkc_market_release", user="qa_reader") == CLOSE_BATCH
