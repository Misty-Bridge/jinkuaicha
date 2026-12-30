"""Small coverage audit. Never emit, train on, or score price paths."""
from collections import Counter
from datetime import date,timedelta
from pathlib import Path
import hashlib,json,math,sys

if not __debug__:
    raise RuntimeError("assertions required")
data=Path(sys.argv[1])/"probe-2015"
closed="""20150101-20150103 20150218-20150224 20150405-20150406 20150501-20150503 20150620-20150622 20150903-20150905 20151001-20151007
20160101-20160103 20160207-20160213 20160402-20160404 20160430-20160502 20160609-20160611 20160915-20160917 20161001-20161007
20170101-20170102 20170127-20170202 20170402-20170404 20170429-20170501 20170528-20170530 20171001-20171008"""
days=set()
d=date(2015,1,1)
while d<=date(2017,12,31):
    k=d.strftime("%Y%m%d")
    if d.weekday()<5 and not any(lo<=k<=hi for lo,hi in (x.split("-") for x in closed.split())):
        days.add(k)
    d+=timedelta(days=1)
print("Expected sessions",len(days),dict(sorted(Counter(x[:4] for x in days).items())))
for symbol in ("000852","000061","399006"):
    body=(data/(symbol+".json")).read_bytes()
    receipt=json.loads((data/(symbol+".receipt.json")).read_bytes())
    assert hashlib.sha256(body).hexdigest()==receipt["input_sha256"] and not receipt["formal_eligible"]
    doc=json.loads(body)
    rows=doc["data"]
    cn=symbol=="399006"
    if cn:
        assert rows["indexCode"]==symbol and rows["item"][5]=="close"
        name=rows["indexName"]
        rows=rows["data"]
    else:
        name=rows[0]["indexNameCnAll"]
        assert all(r["indexCode"]==symbol and r["indexNameCnAll"]==name for r in rows)
    valid=set();duplicates=[];invalid=[]
    for r in rows:
        stamp=r[0].replace("-","") if cn else r["tradeDate"]
        value=r[5] if cn else r["close"]
        if stamp in valid:
            duplicates.append(stamp)
        if isinstance(value,(float,int)) and math.isfinite(value) and value>0:
            valid.add(stamp)
        else:
            invalid.append(stamp)
    print(symbol,name,len(rows),"covered",len(valid&days),"outside",sorted(valid-days)[:10],
          "missing",sorted(days-valid)[:10],"duplicates",duplicates[:10],"invalid",invalid[:10])
