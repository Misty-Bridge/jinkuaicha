CREATE SCHEMA IF NOT EXISTS jkc_formula;
CREATE TABLE IF NOT EXISTS jkc_formula.groups (
 id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
 user_id uuid NOT NULL REFERENCES jkc_identity.accounts(id) ON DELETE CASCADE,
 name text NOT NULL CHECK (length(btrim(name)) BETWEEN 1 AND 100),
 description text CHECK (length(description)<=1000),
 sort_order integer NOT NULL DEFAULT 0,
 created_at timestamptz NOT NULL DEFAULT now(),
 updated_at timestamptz NOT NULL DEFAULT now(),
 UNIQUE(user_id,id), UNIQUE(user_id,name)
);
CREATE TABLE IF NOT EXISTS jkc_formula.formulas (
 id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
 user_id uuid NOT NULL REFERENCES jkc_identity.accounts(id) ON DELETE CASCADE,
 group_id bigint,
 name text NOT NULL CHECK (length(btrim(name)) BETWEEN 1 AND 100),
 expression text NOT NULL CHECK (length(expression) BETWEEN 1 AND 1000),
 description text CHECK (length(description)<=1000),
 sort_order integer NOT NULL DEFAULT 0,
 version bigint NOT NULL DEFAULT 1 CHECK (version>0),
 created_at timestamptz NOT NULL DEFAULT now(),
 updated_at timestamptz NOT NULL DEFAULT now(),
 UNIQUE(user_id,name),
 FOREIGN KEY(user_id,group_id) REFERENCES jkc_formula.groups(user_id,id) DEFERRABLE INITIALLY DEFERRED
);
