CREATE TABLE IF NOT EXISTS ingest_point (
    kind text NOT NULL, code varchar(6) NOT NULL, day date NOT NULL,
    observed timestamp NOT NULL, data jsonb NOT NULL, PRIMARY KEY(kind,code,day)
);
CREATE TABLE IF NOT EXISTS ingest_task (
    job text NOT NULL,
    slot timestamp NOT NULL, scope text[] NOT NULL,
    completed_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY(job,slot,scope)
);
CREATE TABLE IF NOT EXISTS ingest_health (
 job text NOT NULL, scope text[] NOT NULL, slot timestamp NOT NULL,
 status text NOT NULL, checked_at timestamptz NOT NULL DEFAULT now(),
 PRIMARY KEY(job,scope)
);
CREATE TABLE IF NOT EXISTS ingest_failure (
 job text NOT NULL, scope text[] NOT NULL, slot timestamp NOT NULL,
 status text NOT NULL, attempts integer NOT NULL DEFAULT 1,
 updated_at timestamptz NOT NULL DEFAULT now(), resolved_at timestamptz,
 PRIMARY KEY(job,scope,slot)
);
