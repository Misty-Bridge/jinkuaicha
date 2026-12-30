"""Offline invariant and fault tests. Does not access fund portfolios."""
from copy import deepcopy
from decimal import Decimal as D
from pathlib import Path
from sys import argv
import csv
import json
from dictionary import csv_bytes, check, sha256
from weights import read, tables, PRIMARY, PEER, TAXONOMY


def main(root, out):
    raw = root/"2019-raw"
    original = [read(raw/"sse50-indexed.csv",PRIMARY),read(raw/"sse50-peer.csv",PEER),
                read(out/"2019Q4.csv",TAXONOMY)]
    stocks,sectors = tables(*original)
    for group, name in ((stocks,"sse50.csv"),(sectors,"sectors.csv")):
        check(csv_bytes(group)==(out/name).read_bytes(),"drift")
    total = sum(D(r["weight_pct"]) for r in stocks)
    # Construct one feasible point. Do not publish it as a measured vector.
    shifted = [(D(r["weight_pct"])-(total-D(100))/50,r["section"]) for r in stocks]
    check(sum(w for w,_ in shifted)==100,"simplex")
    for row in sectors:
        value = sum(w for w,s in shifted if s == row["section"])
        check(D(row["lower_pct"]) <= value <= D(row["upper_pct"]), "sector constraint")
    mutations=[
        (0,0,"symbol",original[0][1]["symbol"]), (0,0,"row","2"),(1,0,"close_cny","1.23"),
        (0,0,"weight_pct","1.0"), (0,0,"weight_pct","10.00"),
        (0,0,"shares_10k","1"), (1,3,"market_value_10k_cny","1"),
        (2,1,"symbol","AAA"),(2,1,"symbol",original[2][0]["symbol"])]
    for k,i,name,val in mutations:
        changed = deepcopy(original)
        changed[k][i][name]=val
        try: tables(*changed)
        except ValueError: continue
        raise RuntimeError("bad input accepted")
    print(json.dumps(dict(rejected=len(mutations),industry=19,rows=50,feasible=True,
        manifest=sha256((out/"manifest.json").read_bytes()).hexdigest())))


if __name__ == "__main__":
    main(*map(Path,argv[1:]))
