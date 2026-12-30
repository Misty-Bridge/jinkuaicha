"""Isolated negative tests on extracted CNI cells. No network or workbook edits."""
from decimal import Decimal as D
from pathlib import Path
from unittest.mock import patch
import json
import sys

import verify_cni_monthly as cni


def test(root):
    rejected = 0
    cases = []
    days = cni.month_end(root)
    for year in cni.REPORTS:
        src = root / f"industry/official-weights/cnindex-{year}09.xlsx"
        value = cni.worksheet(cni.verified(src, cni.REPORTS[year][3]), year)
        e, s, m = cni.extract(root, year, days[year])
        cni.check(len(e) == 10 and len(s) == 11 and m["publication_time"] is None, "baseline")
        cni.check(sum(D(row[6]) for row in e) == D(m["identified_pct"]) / 100, "top-10 fractions")
        cni.check(sum(D(row[6]) for row in s if row[7] == "reported") == 1, "sector fractions")
        cni.check([x[4:7] for x in s if x[7] == "literal_dash"] == [["", "", ""]] * 3, "dash treatment")
        # Only modify the in-memory callback, leaving raw workbooks and their hashes unchanged.
        tests = [
            ("wrong_period", {"J2": "2026年11月"}), ("wrong_symbol", {"A4": "unknown"}),
            ("wrong_close", {"J6": value("J6") + D(".01")}), ("wrong_denominator", {"J13": 90}),
            ("ranking_by_contribution", {"G27": "贡献前10名样本公司"}),
            ("duplicate_symbol", {"G30": value("G29")}), ("wrong_market", {"G30": "600000"}),
            ("out_of_order", {"J29": value("J30"), "J30": value("J29")}),
            ("lost_precision", {"J38": value("J38").quantize(D(".01"))}),
            ("ratio_instead_of_pct", {"J29": value("J29") / 100}),
            ("sector_bad_count", {"H16": value("H16") + 1}),
            ("sector_bad_sum", {"I16": value("I16") - D(".01")}),
            ("sector_duplicate", {"G16": value("G17")}), ("dash_to_zero", {"H26": 0, "I26": D(0)}),
            ("partly_missing", {"H26": 1}),
        ]
        for name, bad in tests:
            with patch.object(cni, "worksheet", return_value=lambda key: bad[key] if key in bad else value(key)):
                try:
                    cni.extract(root, year, days[year])
                except ValueError:
                    rejected += 1
                    continue
                raise RuntimeError(f"{year} unexpectedly admitted {name}")
        cases.append(dict(year=year, tested=[name for name, _ in tests]))
    print(json.dumps({"scope": "CNI_monthly_source_only", "bad_inputs_rejected": rejected, "cases": cases}))


if __name__ == "__main__":
    test(Path(sys.argv[1]))
