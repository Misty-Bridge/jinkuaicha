"""Reconcile SSE50's retrospective table. Inputs are local numeric facts only."""
import csv
import io
import json
from datetime import datetime, timezone
from decimal import Decimal as D
from hashlib import sha256
from pathlib import Path
import re
import sys

from dictionary import check, csv_bytes, hashed, write_once

BOOK = "https://www.sse.com.cn/aboutus/publication/factbook/documents/c/10170562/files/da4f403a0b7443fa9b2ba2e002d38f10.pdf"
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin, control
PRIMARY = study_pin("sse50_table")
PEER = study_pin("sse50_cross")
TAXONOMY = study_pin("industry_2019")


def read(path, pin):
    return list(csv.DictReader(io.StringIO(hashed(path, pin).decode("utf-8"))))


def one_per_code(rows, total):
    lookup = {r["symbol"]:r for r in rows}
    check(len(lookup) == len(rows) == total and all(re.fullmatch(r"\d{6}", s) for s in lookup), "universe")
    return lookup


def feasible(a, b, price):
    # Both share counts and market values are integer multiples of ten
    # thousand on paper. Test joint rounding without using a guessed share count.
    half = D("0.5")
    return (a-half)*price <= b+half and (a+half)*price >= b-half


def bounds(x, n, total):
    h = D("0.005")
    # Tight marginal closure assuming rounding to nearest and a simplex.
    lower = max(D(0), x-n*h, D(100)-((total-x)+(50-n)*h))
    upper = min(D(100), x+n*h, D(100)-((total-x)-(50-n)*h))
    check(lower <= upper and (n == 50 or lower <= x <= upper), "inconsistent rounding")
    return dict(weight_pct=f"{x:.2f}", weight_fraction=f"{x/100:.4f}",
                lower_pct=f"{lower:.3f}", upper_pct=f"{upper:.3f}",
                lower_fraction=f"{lower/100:.5f}", upper_fraction=f"{upper/100:.5f}")


def tables(main, peer, tax):
    check([(int(r["pdf_page"]),int(r["row"])) for r in main] ==
          [(59,i+1) for i in range(32)]+[(60,i+1) for i in range(18)], "primary pages")
    primary = one_per_code(main, 50)
    cross = one_per_code(peer, 50)
    check(primary.keys() == cross.keys() and list(primary) == sorted(primary), "peer universe")
    lookup = one_per_code(tax, 3770)
    check(primary.keys() <= lookup.keys(), "missing industry")
    check(all(re.fullmatch(r"\d+\.\d{2}",r[k]) for r in main for k in ["weight_pct","close_cny"]), "precision")
    total = sum(D(r["weight_pct"]) for r in main)
    check(total == D(control("sse50_total_pct")) and bounds(total, 50, total)["lower_pct"] == "100.000", "total")
    stock = []
    for code,r in primary.items():
        p, c = cross[code], lookup[code]
        check(c["quarter_end"] == "2019-12-31" and c["announced_day"] == "2020-01-10", "taxonomy date")
        check(all(r[k] == p[k] for k in ("close_cny","shares_10k","market_value_10k_cny")), "duplicate table")
        a,b = D(r["shares_10k"]),D(r["market_value_10k_cny"])
        x,y = D(r["close_cny"]),D(r["weight_pct"])
        check(a>0 and b>0 and x>0 and y>0 and feasible(a,b,x), "stock arithmetic")
        check(not feasible(a,b,x-D(".01")) and not feasible(a,b,x+D(".01")), "ambiguous price tick")
        stock.append(dict(index_id="sh000016", symbol=code, section=c["section"], division=c["division"],
                          close_cny=r["close_cny"], **bounds(y,1,total),
                          pdf_page=r["pdf_page"], row=r["row"], print_page=int(r["pdf_page"])-8,
                          shares_10k=r["shares_10k"], market_value_10k_cny=r["market_value_10k_cny"],
                          peer_pdf_page=p["pdf_page"], peer_row=p["row"],
                          csrc_page=c["page"], csrc_row=c["row"], section_evidence=c["section_evidence"],
                          as_of_candidate="2019-12-31", as_of_explicit=0, use="ex_post_only"))
    sectors = []
    for section in "ABCDEFGHIJKLMNOPQRS":
        group = [r for r in stock if r["section"] == section]
        value = sum((D(r["weight_pct"]) for r in group), D(0))
        sectors.append(dict(section=section, count=len(group), **bounds(value,len(group),total)))
    check(sum(d["count"] for d in sectors) == 50 and
          sum(D(d["weight_pct"]) for d in sectors) == total, "coverage")
    return stock,sectors


def main(root, dest):
    raw = root/"2019-raw"
    a = read(raw/"sse50-indexed.csv", PRIMARY)
    b = read(raw/"sse50-peer.csv", PEER)
    c = read(dest/"2019Q4.csv", TAXONOMY)
    rows, groups = tables(a,b,c)
    pins = {"2019Q4.csv":TAXONOMY, "2019Q4.json":sha256((dest/"2019Q4.json").read_bytes()).hexdigest(),
            "sse50.csv":write_once(dest/"sse50.csv",csv_bytes(rows)),
            "sectors.csv":write_once(dest/"sectors.csv",csv_bytes(groups))}
    total = sum(D(row["weight_pct"]) for row in rows)
    manifest = dict(schema="index.replay.sse50.2019.v1", index="sh000016", candidate_date="2019-12-31",
        time_basis="2019 annual review; snapshot table omits date; end-of-year interpretation only",
        source=BOOK, primary_pdf_pages=[59,60], primary_print_pages=[51,52], other_price_pdf_pages=[61,62,63,64,65,66],
        source_file_sha256=None, numeric_transcript_sha256=PRIMARY,
        corroboration_transcript_sha256=PEER, retrieval="externally supplied numeric transcript of the public PDF",
        other_price_table_independent=False, price_ticks_unique=50, rows=50, mapped=50,
        raw_sum_pct=str(total), sum_lower_pct=str(total-D(".250")), sum_upper_pct=str(total+D(".250")),
        raw_normalized=False, bound_rule="closed nearest 0.01 pp cells intersected with sum 100; marginal only",
        publication_day_csrc="2020-01-10", publication_day_sse=None, historical_first_seen=None,
        use="retrospective_only", training=False, display_permission=False, sha256=pins)
    pin = write_once(dest/"manifest.json",(json.dumps(manifest,indent=2,sort_keys=True)+"\n").encode())
    write_once(dest/"manifest.sha256",(pin+"  manifest.json\n").encode())
    print(json.dumps({"files":pins, "manifest":pin}, sort_keys=True))


if __name__ == "__main__":
    main(*map(Path,sys.argv[1:]))
