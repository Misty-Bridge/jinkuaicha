"""Approved local projections only. No model, NAV, labels or issuer profile inputs."""
import csv
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import re
from prepare_a import iso, require, sha

MEMBERS = "code,board,size_rank,u"
PRICES = "code,date,open,high,low,close,volume,amount,status,price_eligible"
def signature(folder):
    files=("membership.csv","price.csv")
    require(folder.is_dir() and not folder.is_symlink(),"input directory")
    # Do not enumerate the parent: only these two approved names are inputs.
    for name in files:require((folder/name).is_file() and not (folder/name).is_symlink(),"file status")
    text="".join(sha(folder/name)+"  "+name+"\n" for name in files)
    return hashlib.sha256(text.encode()).hexdigest()

def rows(path,schema):
    with path.open(encoding="ascii",newline="") as f:
        reader=csv.reader(f,quoting=csv.QUOTE_NONE)
        cols=schema.split(",")
        require(next(reader)==cols,"price or membership header")
        for r in reader:
            require(len(r)==len(cols),"row width")
            yield r

def roster(source):
    result={}
    for c,b,r,u in rows(source/"membership.csv",MEMBERS):
        require(re.fullmatch("[0-9]{6}",c) and c not in result and b in ("ETF","LOF"),"membership")
        require(r.isdigit() and int(r)>0 and u in ("0","1"),"rank or group status")
        result[c]=(b,int(r),int(u))
    require(result and list(result)==sorted(result),"membership order")
    return result

def identity(members):
    keys=sorted(members,key=lambda c:(members[c][0],members[c][1],c))
    def digest(codes):return hashlib.sha256("".join(c+"\n" for c in codes).encode()).hexdigest()
    return digest(keys),digest(c for c in keys if members[c][2])

def decimal(s):
    require(re.fullmatch("[0-9]+(?:[.][0-9]+)?",s),"decimal price or volume")
    return Decimal(s)

def stage(source,digest,dest,roots,expected):
    require(signature(source)==digest,"price projection digest")
    members=roster(source)
    require(identity(members)==roots,"unapproved membership")
    dest.mkdir()
    with (dest/"members.csv").open("x",encoding="ascii",newline="") as f:
        writer=csv.writer(f,lineterminator="\n")
        writer.writerow(MEMBERS.split(","))
        writer.writerows((k,*v) for k,v in members.items())
    prices=rows(source/"price.csv",PRICES)
    n=0
    with (dest/"quotes.csv").open("x",encoding="ascii",newline="") as f:
        w=csv.writer(f,lineterminator="\n")
        w.writerow(("code","date","status","price"))
        first=None
        for code in members:
            dates=[]
            for _ in range(expected):
                c,d,o,h,l,p,v,a,status,use=next(prices)
                require(c==code and iso(d) and (not dates or d>dates[-1]),"price sequence")
                require(re.fullmatch("[a-z0-9_]{1,80}",status) and use in ("0","1"),"market status")
                require((status=="positive_volume")==bool(int(use)),"quote flag")
                if use=="1":
                    op,hi,lo,cl,volume,amount=map(decimal,(o,h,l,p,v,a))
                    require(0<lo<=cl<=hi and lo<=op<=hi and volume>0 and amount>0,"invalid confirmed quote")
                w.writerow((c,d.replace("-",""),status,p if use=="1" else ""))
                n+=1;dates.append(d)
            if first is None:first=dates
            else:require(first==dates,"price calendar mismatch")
        require(next(prices,None) is None,"extra price rows")
    require(signature(source)==digest,"market input changed")
    receipt=dict(source=digest,members=len(members),days=expected,rows=n,roots=roots)
    (dest/"intake.json").write_bytes((json.dumps(receipt,indent=2,sort_keys=True)+"\n").encode())
    print(json.dumps(receipt,sort_keys=True))
