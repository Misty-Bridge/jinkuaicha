-- Single prepared statement. Never substitute literals. No output except a count.
-- Bind legacy UUID, reviewer UUID, one-time case UUID, approval timestamp, SHA256 proof.
WITH reviewed AS (
 SELECT a.id,a.role,a.state FROM jkc_identity.accounts a
 JOIN jkc_identity.legacy l ON l.account_id=a.id
 WHERE current_user='jkc_verifier' AND current_database() NOT IN ('postgres','template0','template1')
 AND a.id=$1::uuid AND a.state='pending' AND a.password_hash IS NULL
 AND a.role='user' AND l.source='supabase+backend-v2' AND NOT l.confirmed
 AND l.source_status='active' AND l.source_revision IS NOT NULL
 AND lower(trim(l.snapshot->>'email'))=a.email AND l.snapshot->>'id'=a.id::text
 AND $2::uuid<>a.id AND $3::uuid NOT IN ($2,a.id)
 AND $4::timestamptz BETWEEN now()-interval '5 minutes' AND now()
 AND octet_length($5::bytea)=32
 AND NOT EXISTS (SELECT FROM jkc_identity.account_closures c WHERE c.account_id=a.id)
 AND NOT EXISTS (SELECT FROM jkc_identity.audit e WHERE e.event_id=$3)
 FOR UPDATE OF a
), issued AS (
 INSERT INTO jkc_identity.recovery AS r(account_id,requested_at,digest,expires_at,attempts,next_attempt)
 SELECT id,now(),$5,now()+interval '15 minutes',1,now()+interval '1 minute' FROM reviewed
 ON CONFLICT(account_id) DO UPDATE SET requested_at=now(),digest=$5,expires_at=now()+interval '15 minutes',
 attempts=CASE WHEN r.requested_at<now()-interval '30 minutes' THEN 1 ELSE r.attempts+1 END,
 next_attempt=now()+interval '1 minute'
 WHERE r.next_attempt<=now() AND r.digest IS DISTINCT FROM $5
 AND (r.attempts<3 OR r.requested_at<now()-interval '30 minutes')
 RETURNING account_id
), recorded AS (
 INSERT INTO jkc_identity.audit(event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions)
 SELECT $3,$2,id,'manual_recovery_approved',role,state,role,state,0
 FROM reviewed JOIN issued ON account_id=id RETURNING 1
)
SELECT count(*) FROM recorded;
