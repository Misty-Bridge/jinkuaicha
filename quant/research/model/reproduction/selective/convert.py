"""Strict adapter for the preselected, blinded model diagnostics, never quotes."""
import argparse
import csv
import datetime as dt
import hashlib
import math
import pathlib
import re
import sys

FIELDS = "code,date,release,anchor,dividend,split,lo,hi,ilo,ihi,w,a,rows".split(",")
csv.field_size_limit(8_000_000)


def clock(s, fmt="%Y%m%d%H%M%S"):
    if not s.isascii() or not s.isdigit() or dt.datetime.strptime(s,fmt).strftime(fmt) != s:
        raise ValueError("bad clock")
    return int(s)


def numbers(x):
    if not all(math.isfinite(float(s)) and re.fullmatch(r"[+-]?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?", s) for s in x):
        raise ValueError("bad numbers")
    return [float(s) for s in x]


def cases(path):
    seen=set()
    with path.open(encoding="utf-8-sig", newline="") as fh:
        rd=csv.DictReader(fh)
        if rd.fieldnames!=FIELDS:
            raise ValueError("unblinded or malformed header")
        for line,r in enumerate(rd,2):
            if not re.fullmatch("[0-9]{6}",r["code"]) or None in r or None in r.values():
                raise ValueError("bad code or shape on line %d"%line)
            date=clock(r["date"],"%Y%m%d")
            case="%s_%s"%(date,r["code"])
            release=clock(r["release"])
            if case in seen or release>date*1_000_000+150500:
                raise ValueError("bad case/release "+case)
            seen.add(case)
            w=numbers(r["w"].split(";"))
            a=numbers(r["a"].split(";"))
            rows=[s.split(";") for s in r["rows"].split("|")]
            if not(1<=len(w)==len(a)<=512 and 126<=len(rows)<=252):
                raise ValueError("bad input dimensions "+case)
            prev=0
            for row in rows:
                if len(row)!=len(w)+3 or not (prev<clock(row[0])<=clock(row[1])<=release):
                    raise ValueError("bad row clock/size "+case)
                numbers(row[2:])
                prev=int(row[0])
            H,d,s,lo,hi,il,ih=numbers([r[k] for k in FIELDS[3:10]])
            if not(H>0 and s>0 and d>=0 and 0<lo<=il<=ih<=hi and min(w)>=0 and abs(sum(w)-1)<1.e-10):
                raise ValueError("bad anchor/bounds/weights "+case)
            p=(H*(1+sum(x*y for x,y in zip(a,w)))-d)/s
            if not il-1.e-11*max(1,p)<=p<=ih+1.e-11*max(1,p):
                raise ValueError("point outside "+case)
            yield case,release,H,d,s,p,lo,hi,il,ih,w,a,rows
        if not seen:
            raise ValueError("empty input")


def convert(src,dst):
    count=0
    with dst.open("x",encoding="ascii",newline="\n") as fh:
        for case,T,H,d,s,v,lo,hi,il,ih,w,a,rows in cases(src):
            print(case,len(rows),len(w),T,H,d,s,v,lo,hi,il,ih,file=fh)
            print(*w,file=fh)
            print(*a,file=fh)
            for row in rows:
                print(*row,file=fh)
            count+=1
    print("cases",count)
    for path in (src,dst):
        h=hashlib.sha256()
        with path.open("rb") as fh:
            for block in iter(lambda:fh.read(1048576),b""):
                h.update(block)
        print(h.hexdigest(), path.name)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("model_only_csv", type=pathlib.Path)
    p.add_argument("output", type=pathlib.Path)
    args=p.parse_args()
    convert(args.model_only_csv,args.output)
