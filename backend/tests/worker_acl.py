"""Worker grants shared by both positive and negative synthetic replays."""
from hashlib import sha256

from isolation import ROOT


def worker_cluster(case, db):
    db.schema("storage/schema.sql","ingest/schema.sql","ingest/worker.sql","storage/archive.sql")
    db.sql("""CREATE ROLE qa_worker LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT NOBYPASSRLS;
           REVOKE CREATE ON SCHEMA public FROM PUBLIC;
           REVOKE TEMPORARY ON DATABASE postgres FROM PUBLIC;
           ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT 'trading';""")
    grants=(ROOT/"ingest/worker-grants.sql").read_bytes()
    print("worker grant sha256="+sha256(grants).hexdigest())
    db.sql("\\set worker qa_worker\n"+grants.decode("utf8"))
    allowed=db.sql("""SELECT current_user,rolsuper,rolbypassrls,rolcreaterole,rolcreatedb,
        has_database_privilege(current_user,current_database(),'TEMP'),
        has_schema_privilege(current_user,'public','CREATE'),
        has_table_privilege(current_user,'jkc_archive_authority','UPDATE,INSERT,DELETE'),
        has_table_privilege(current_user,'jkc_archive_revision','UPDATE,DELETE'),
        has_column_privilege(current_user,'jkc_ingest_recheck','claimed_at','UPDATE'),
        has_column_privilege(current_user,'jkc_ingest_recheck','detected_at','UPDATE'),
        has_column_privilege(current_user,'jkc_ingest_original','body','UPDATE')
        FROM pg_roles WHERE rolname=current_user""",user="qa_worker")
    case.assertEqual(allowed,"qa_worker|f|f|f|f|f|f|f|f|t|t|f")
