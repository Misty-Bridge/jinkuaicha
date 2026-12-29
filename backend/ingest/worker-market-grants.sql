-- Initial handover only. No permission to insert archive revisions.
-- psql -X -v ON_ERROR_STOP=1 -v worker=<restricted_role> -f worker-market-grants.sql
\set market_only 1
\ir worker-grants.sql
