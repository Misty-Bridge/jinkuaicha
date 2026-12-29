"""Exercise the real archive CLI against a fresh PostgreSQL 14 socket only."""
from pathlib import Path
import json
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from fixtures import MON, configure, seed, sql_json
from isolation import Sandbox


def review(binary):
    with Sandbox() as db:
        configure(db)
        checks = 0

        def submit(batch, expected, reason=None):
            nonlocal checks
            env = db.runtime()
            cmd = [binary, "--day", MON, "--batch-file", "-"]
            packet = json.dumps({"batch_id": batch})
            before = db.sql("SELECT md5(string_agg(to_jsonb(d)::text,',' ORDER BY code,trade_date)) FROM fund_daily d")
            planned = json.loads(db.run(cmd, text=packet, env=env).stdout)
            assert planned["state"] == expected, (batch, planned["state"])
            if reason:
                assert planned["reason"] == reason, (batch, planned["reason"])
            result = db.run([*cmd, "--apply", "--expect", planned["fingerprint"]],
                            text=packet, env=env, check=False)
            assert result.returncode == (0 if expected == "complete" else 3)
            body = json.loads(result.stdout)
            assert body["state"] == expected and body["verified"] == (expected != "failed")
            if expected == "failed":
                assert body["saved"] == 0 and not body["codes"] and not body["zero_codes"]
                assert before == db.sql("SELECT md5(string_agg(to_jsonb(d)::text,',' ORDER BY code,trade_date)) "
                                        "FROM fund_daily d")
            checks += 1
            return body

        def prior(s, codes):
            return {"trade_date": MON, "expected": 20, "saved": len(codes), "codes": codes,
                    "missing_codes": sorted(set(s["codes"]) - set(codes)), "excluded": {},
                    "universe": 20, "price_saved": len(codes)}

        def insert(receipt):
            db.sql(f"""INSERT INTO archive_daily(trade_date,due_at,state,run_id,expected,saved,receipt)
                VALUES ('{MON}',date '{MON}'+interval '32 hours','manual','original',20,
                    {receipt["saved"]},{sql_json(receipt)})""")

        def positive(z):
            db.sql(f"""UPDATE fund_daily SET close=1.03,volume=3,amount=309,data_source='tencent_kline',
                suspension_status='trading' WHERE trade_date='{MON}' AND code='{z}'""")

        def damage(z):
            # Simulate a lost stored price with a valid zero proof still present.
            db.sql(f"""UPDATE fund_daily SET close=NULL,volume=NULL,amount=NULL,data_source=NULL,
                fetch_batch_id=NULL,premium_rate=NULL,suspension_status='unknown'
                WHERE trade_date='{MON}' AND code='{z}'""")

        # A legacy stored price has disappeared. Even strong zero evidence and
        # a current price ratio of exactly 95% cannot turn it into a zero.
        s = seed(db)
        z = s["zeros"][0]
        insert(prior(s, s["codes"]))
        blocked = submit("legacy", "failed", "prior_price_lost")
        assert z in blocked["protected_codes"]
        positive(z)
        assert not submit("restored", "complete")["zero_codes"]

        # Old receipts that predate the explicit zero fields are all prices.
        s = seed(db)
        old = prior(s, s["codes"])
        del old["price_saved"]
        insert(old)
        submit("before-zeros", "failed", "prior_price_lost")

        # An older legacy attempt is still binding after a later receipt.
        s = seed(db)
        z = s["zeros"][0]
        old = prior(s, s["saved"])
        old["prior_receipts"] = [prior(s, s["codes"][1:])]
        insert(old)
        submit("legacy-history", "failed", "prior_price_lost")

        # The last successful C++ receipt, even across several unsuccessful
        # attempts, protects its exact priced members.
        s = seed(db)
        z = s["zeros"][0]
        positive(z)
        assert not submit("priced", "complete")["zero_codes"]
        damage(z)
        submit("retracted", "failed", "prior_price_lost")
        submit("retried", "failed", "prior_price_lost")
        positive(z)
        assert not submit("recovered", "complete")["zero_codes"]

        # Genuine zero records can stay zero, then be promoted to a valid price.
        s = seed(db)
        z = s["zeros"][0]
        assert submit("zero", "complete")["zero_codes"] == [z]
        assert submit("zero-repeat", "complete")["zero_codes"] == [z]
        positive(z)
        assert not submit("upgraded", "complete")["zero_codes"]
        damage(z)
        submit("after-upgrade", "failed", "prior_price_lost")

        # Misbound zero counts or provenance must fail without any new revision.
        for change in ({"price_saved": 19}, {"zero_codes": ["500999"], "price_saved": 19},
                       {"zero_codes": [z], "price_saved": 19, "zero_evidence": {}},
                       {"prior_receipts": [{}]}, {"expected_codes": s["codes"][1:]}):
            s = seed(db)
            insert({**prior(s, s["codes"]), **change})
            result = db.run([binary, "--day", MON], check=False, env=db.runtime())
            assert result.returncode == 2 and not result.stdout
            assert db.sql("SELECT count(*) FROM jkc_archive_revision") == "0"
            checks += 1

        print(f"PASS {checks} archive price retention checks")


if __name__ == "__main__":
    if not __debug__ or len(sys.argv) != 2:
        raise SystemExit("usage: python3 -I -B tools/verify-archive-prices.py ARCHIVE")
    review(Path(sys.argv[1]).resolve(strict=True))
