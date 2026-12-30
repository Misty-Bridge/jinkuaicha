"""Independent event/date controls for the ex-post stage. No estimates are used to make labels."""
import csv
from datetime import date,timedelta
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import json
import sys

from prepare_d import LABELS, NON, IDENTITY, CHECKS, signature, prepare, CASES
from fixture21 import save, synth


def load(p):
    with p.open(encoding="ascii",newline="") as file:return list(csv.DictReader(file))


def modify(path,rows):
    with path.open("w",newline="",encoding="ascii") as file:
        w=csv.DictWriter(file,list(rows[0]),lineterminator="\n")
        w.writeheader();w.writerows(rows)


def test(exe):
    proof={}
    with TemporaryDirectory() as tmp:
        root=Path(tmp)/"fake"
        synth(root,14)
        layer=root/"D";layer.mkdir()
        panel=load(root/"A/rows.csv")
        codes=sorted({r["code"] for r in panel})
        days=sorted({r["date"] for r in panel})
        parse=lambda d:date(int(d[:4]),int(d[4:6]),int(d[6:]))
        dates=list(map(parse,days))
        pick=next(i for i,d in enumerate(dates[1:],1) if d-dates[i-1]>timedelta(days=1))
        prev,day=dates[pick-1],dates[pick]
        gap=day-timedelta(days=1)
        rule={0:"identity_type_within_one_bp",1:"no_external_entry",2:"missing_prior",
              3:"event_type_conflict",4:"factor_conflict",5:"multiple_events",6:"unknown_external_event",
              7:"event_without_nav",8:"unexplained_return_over_one_bp"}
        rows=[];events=[]
        for i,c in enumerate(codes):
            for d in dates:
                is_event=d==day and i in rule
                missing=d==day and i==7
                event="dividend" if is_event and i in (0,1,4) else "split" if is_event and i==5 else "none"
                if is_event:
                    external={1:"",3:"split",5:"split|dividend",6:"unknown",8:""}.get(i,"dividend")
                    events.append((c,d,"" if i==2 else prev,1,"" if i==2 else 1,event,external,rule[i]))
                if d==prev and i==10:event="split"
                rows.append((c,d,"" if missing else "1.0000","" if missing else event,int(not missing),0,0))
        save(layer/"labels.csv",LABELS,rows)
        save(layer/"identity.csv",IDENTITY,[(c,int(i!=12),int(i!=11),0,0,0) for i,c in enumerate(codes)])
        save(layer/"non_sessions.csv",NON,[(codes[9],gap,1.,"unknown")])
        save(layer/"events.csv",CHECKS,events)
        out=root/"new"
        prepare(layer,signature(layer),out,first=dates[0].isoformat(),last=dates[-1].isoformat(),size=len(codes),days=len(days))
        check=json.loads((out/"certificate.json").read_text())
        assert check["label_evidence"]["joint_documented"]==0
        assert set(check["reasons"])==set(rule.values())
        for case in CASES:
            dest=root/("nav-"+case)
            result=subprocess.run([exe,"D-nav",root/"A",root/"B",out/case,dest,days[-1][:6]+"31"],text=True,capture_output=True)
            if result.returncode:raise AssertionError(result.stderr)
            records=load(dest/"brier.csv")
            p={r["code"]:r["label"] for r in records if r["date"]==days[pick]}
            assert all(p[codes[j]]=="unit" for j in [0,1,2,3,4,5,6,9])
            assert p[codes[7]]=="missing" and p[codes[10]]=="ok"
            assert p[codes[8]]==("unit" if case in ("strict","unexplained") else "ok")
            assert all(p[codes[j]]==("unverified_source" if case in ("strict","source_gap") else "ok") for j in (11,12))
            proof[case]=sum(r["observed"]=="1" for r in records)
        for bad,filename in [("dup","labels.csv"),("event_identity","identity.csv"),("imputed","labels.csv"),
                            ("event_flag","events.csv"),("weekend_remap","non_sessions.csv"),
                            ("unit_flag","labels.csv"),("nonpositive","labels.csv"),("missing_date","labels.csv")]:
            file=layer/filename
            original=file.read_bytes();z=load(file)
            if bad=="dup":z.append(z[-1])
            elif bad=="event_identity":z[0]["action_page_code_verified"]="0"
            elif bad=="imputed":next(x for x in z if x["observed"]=="0")["nav"]="0"
            elif bad=="event_flag":z[0]["reason"]="unrecognized"
            elif bad=="weekend_remap":z[0]["date"]=day.isoformat()
            elif bad=="unit_flag":z[0]["unit_verified"]="2"
            elif bad=="nonpositive":z[0]["nav"]="0"
            elif bad=="missing_date":z.pop()
            modify(file,z)
            try:prepare(layer,signature(layer),root/bad,first=dates[0].isoformat(),last=dates[-1].isoformat(),size=len(codes),days=len(days))
            except ValueError:pass
            else:raise AssertionError(bad)
            file.write_bytes(original)
        proof["invalid_branches_rejected"]=8
    print(json.dumps(proof,sort_keys=True))


if __name__=="__main__":test(Path(sys.argv[1]).resolve())
