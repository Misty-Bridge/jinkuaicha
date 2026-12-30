"""D-only local data preparation. Does not read estimates, decisions, or prices."""
from collections import Counter
from contextlib import ExitStack
from decimal import Decimal
from pathlib import Path
import csv
import hashlib
import json
import re

from prepare_a import iso, require, sha
from prepare_c import rows

LABELS="code,date,nav,event,observed,unit_verified,pit"
NON="code,date,nav,event"
IDENTITY="code,nav_code_verified,action_page_code_verified,first_published_verified,unit_verified,pit"
CHECKS="code,date,prior_date,session,prior_session,nav_event,external_event,reason"
EVENTS={"none","dividend","split","unknown"}
REASONS={"identity_type_within_one_bp","no_external_entry","missing_prior","event_type_conflict",
         "factor_conflict","multiple_events","unknown_external_event","event_without_nav",
         "unexplained_return_over_one_bp"}
NAMES=("events.csv","identity.csv","labels.csv","non_sessions.csv")
CASES=("main","source_gap","unexplained","strict")

def signature(folder):
    for name in NAMES:require((folder/name).is_file() and not (folder/name).is_symlink(),"label file status")
    manifest="".join(sha(folder/name)+"  "+name+"\n" for name in NAMES)
    return hashlib.sha256(manifest.encode("ascii")).hexdigest()


def ordered(file,schema):
    prev=None
    for c,d,*fields in rows(file,schema):
        require(re.fullmatch("[0-9]{6}",c) and (prev is None or prev<(c,d)),"label order")
        require(iso(d).year>1900,"economic date")
        prev=(c,d)
        yield c,d,*fields


def identity(folder):
    result={}
    for c,*flags in rows(folder/"identity.csv",IDENTITY):
        require(re.fullmatch("[0-9]{6}",c) and c not in result and set(flags)<={"0","1"},"identity flag")
        result[c]=tuple(int(x) for x in flags)
    require(result and list(result)==sorted(result),"identity order")
    return result


def valid_nav(v):
    return bool(re.fullmatch(r"[0-9]+(?:\.[0-9]+)?",v) and Decimal(v)>0)


def save_events(path,excluded):
    with path.open("x",newline="",encoding="ascii") as f:
        writer=csv.writer(f,lineterminator="\n");writer.writerow(["date","code"])
        for c,d in sorted(excluded):
            writer.writerow([d.replace("-",""),c])


def prepare(folder,expected,out,first,last,size,days):
    require(signature(folder)==expected,"unauthorized D projection")
    ids=identity(folder)
    require(len(ids)==size,"D membership")
    out.mkdir()
    for case in CASES:(out/case).mkdir()
    common=set()
    unexplained=set()
    available=set()
    flagged={}
    dates_by_code={c:[] for c in ids}
    nav_events=Counter()
    reasons=Counter()
    cert=Counter()
    with ExitStack() as group:
        writers={}
        for case in CASES:
            f=group.enter_context((out/case/"targets.csv").open("x",newline="",encoding="ascii"))
            writers[case]=csv.writer(f,lineterminator="\n")
            writers[case].writerow(["date","code","status","nav"])
        for c,d,v,event,observed,verified,pit in ordered(folder/"labels.csv",LABELS):
            require(c in ids and d<=last and {observed,verified,pit}<={"0","1"},"label identity")
            present=observed=="1"
            if present:
                require(valid_nav(v) and event in EVENTS,"invalid observed NAV")
                available.add((c,d))
                if event!="none":
                    common.add((c,d))
                    flagged[c,d]=event
            else:require(not v and not event,"value on missing label")
            if d<first:continue
            dates_by_code[c].append(d)
            nav_id,actions_id,first_verified,unit_id,pit_id=ids[c]
            cert["all"]+=1
            cert["observed"]+=present
            cert["nav_code"]+=present and nav_id
            cert["action_code"]+=present and actions_id
            cert["first_published"]+=present and first_verified
            cert["same_unit"]+=present and unit_id and verified=="1"
            cert["pit"]+=present and pit_id and pit=="1"
            cert["joint_documented"]+=int(present and all(ids[c]) and verified=="1" and pit=="1")
            nav_events[event or "missing"]+=1
            for case,writer in writers.items():
                incomplete=case in ("source_gap","strict") and not (nav_id and actions_id)
                status="missing" if not present else "unverified_source" if incomplete else "ok"
                writer.writerow([d.replace("-",""),c,status,v if status=="ok" else ""])
    calendar=next(iter(dates_by_code.values()))
    require(len(calendar)==days and calendar[-1]==last and all(v==calendar for v in dates_by_code.values()),"target grid")
    sessions=set(calendar)
    for c,d,v,event in ordered(folder/"non_sessions.csv",NON):
        require(c in ids and d<=last and d not in sessions and valid_nav(v) and event in EVENTS,"non-session evidence")
        require((c,d) not in available,"multiple economic dates")
        available.add((c,d))
        if event!="none":
            common.add((c,d));flagged[c,d]=event
    for c,d,prev,session,prev_session,nav_event,external,reason in ordered(folder/"events.csv",CHECKS):
        require(c in ids and d<=last and reason in REASONS and session in ("0","1"),"event classification")
        require((prev and iso(prev)<iso(d) and prev_session in ("0","1")) or (not prev and not prev_session),"previous date")
        if d>=first:require((session=="1")==bool(d in sessions),"session indicator")
        if prev and prev>=first:require((prev_session=="1")==bool(prev in sessions),"previous-session indicator")
        if nav_event:
            require(nav_event in EVENTS,"source event")
        else:require(reason=="event_without_nav","event missing")
        if (c,d) in flagged:require(nav_event==flagged[c,d],"conflicting original tag")
        if external:
            require(ids[c][1] and set(external.split("|"))<={"dividend","split","unknown"},"uncertified external event")
        if reason=="unexplained_return_over_one_bp":
            require(not external and nav_event=="none","not a non-event")
            unexplained.add((c,d))
        else:
            require(external or nav_event in ("dividend","split","unknown"),"unidentified event")
            common.add((c,d))
        reasons[reason]+=1
    require(not common.intersection(unexplained),"overlapping event types")
    for case in CASES:
        save_events(out/case/"events.csv",common|unexplained if case in ("unexplained","strict") else common)
    require(signature(folder)==expected,"D source changed")
    stats=dict(source=expected,roster=size,days=len(calendar),label_evidence=cert,event_flags=nav_events,
               reasons=reasons,event_dates=len(common),non_event_mismatches=len(unexplained),
               no_claim_without_proof=True)
    (out/"certificate.json").write_bytes((json.dumps(stats,sort_keys=True,indent=2)+"\n").encode())
    print("D projection ready",size,days)
