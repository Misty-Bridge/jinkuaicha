"""Offline contract check. Uses actual adapter binaries only in a disposable
fixture. Does not issue any weekly release or execute a market decision."""
import argparse
import csv
import datetime as dt
import hashlib
import re
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import os
from http.client import HTTPConnection
from socket import create_server


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def token(key):
    return digest(("OFFLINE-CONTRACT-FIXTURE/" + str(key)).encode())


def put(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
    path.write_bytes(data)
    return digest(data)


def get(path):
    return json.loads(path.read_bytes())


BOX = []


def all_binaries(a, root):
    # Mount just the audited target libraries, five programs and one fake
    # state directory. No workstation root, source tree or home is visible.
    assert "TEST_LOADER" in os.environ and "TEST_LIBS" in os.environ
    loader = Path(os.environ["TEST_LOADER"]).resolve(strict=True)
    paths = [Path(x).resolve() for x in os.environ["TEST_LIBS"].split(":")]
    binds = {}
    commands = (a.daily, a.daily.with_name("style-daily-reader"), a.funds,
                a.indices, a.indices.with_name("index-deliver"))
    for program in commands:
        assert program.is_absolute() and not program.is_symlink()
        query = subprocess.run([loader, "--library-path", os.environ["TEST_LIBS"], "--list", program],
                               capture_output=True, text=True, check=True, timeout=10)
        for line in query.stdout.splitlines():
            if " => " not in line:
                continue
            key, source = line.strip().split(" => ", 1)
            if key=="/lib64/ld-linux-x86-64.so.2":
                assert Path(source.split(" (",1)[0]).resolve()==loader
                continue
            assert "/" not in key and source != "not found"
            file = Path(source.split(" (", 1)[0]).resolve(strict=True)
            assert any(file.is_relative_to(folder) for folder in paths)
            if key in binds:
                assert binds[key] == file
            binds[key] = file
    opts = ["bwrap","--die-with-parent","--unshare-pid","--unshare-user","--unshare-ipc",
            "--unshare-uts","--dev","/dev","--clearenv","--setenv","TZ","UTC","--cap-drop","ALL",
            "--ro-bind",loader,"/lib64/ld-linux-x86-64.so.2"]
    for soname, lib in binds.items():
        opts.extend(["--ro-bind",lib,"/lib/x86_64-linux-gnu/"+soname])
    for exe in commands:
        opts.extend(["--ro-bind",exe,exe])
    opts.extend(["--bind",root,root,"--chdir",root])
    print(f"Offline target namespace: {len(commands)} programs, {len(binds)} target shared libraries plus loader")
    return opts


def loader(loopback=False):
    if BOX:
        return BOX + ([] if loopback else ["--unshare-net"])
    if "TEST_LOADER" not in os.environ:
        return []
    return [os.environ["TEST_LOADER"], "--library-path", os.environ["TEST_LIBS"]]


def read_policy_test(reader, directory, root, policy, browser):
    with create_server(("127.0.0.1", 0)) as addr:
        port = addr.getsockname()[1]
    args = [*loader(True),reader,directory,str(port),root/"selection-grant.json"]
    def check(status):
        conn = HTTPConnection("127.0.0.1", port, timeout=5)
        try:
            conn.request("GET","/style/api/selection")
            response = conn.getresponse()
            assert response.status == status and "no-store" in response.getheader("Cache-Control")
            data = json.loads(response.read())
            if status == 200:
                assert 0 < int(response.getheader("X-Style-Valid-Ms")) <= 30000
                assert data["scope"] == "forward" and data["mode"]=="reference"
                assert len(data["funds"])==200 and data["funds"][1]["barrier"]=="off_grid"
                assert not any(k in data for k in ("grants","receipt","permit_sha256"))
                assert all("estimate" not in f["nav"] and "price" not in f for f in data["funds"])
            else:
                assert data=={"error":"unavailable"}
        finally:
            conn.close()
    with subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as child:
        try:
            for i in range(100):
                try:
                    check(200)
                    break
                except OSError:
                    assert i<99 and child.poll() is None
                    time.sleep(.02)
            if browser:
                run_node, script = browser
                expected=get(directory/"current.json")["hash"]
                subprocess.run([run_node,script,str(port),expected],check=True,timeout=35)
            put(root/"funds/policy.json",{**policy,"display":False})
            check(503)
            put(root/"funds/policy.json",policy)
            check(200)
        finally:
            child.terminate()
            try:
                child.wait(4)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()


def run(cmd, status=0, wire=None):
    r = subprocess.run([*loader(),*cmd], text=True, input=wire, capture_output=True, timeout=50)
    reason=json.loads(r.stdout).get("status") if r.returncode==3 and r.stdout.startswith("{") else None
    assert r.returncode == status, (Path(cmd[0]).name, cmd[1] if isinstance(cmd[1],str) else "", r.returncode, reason)
    return r.stdout


def main():
    if not __debug__:
        raise SystemExit("Run without -O: verification requires assertions")
    parser = argparse.ArgumentParser()
    for name in ("daily", "funds", "indices", "calendar", "monitor", "scratch"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--boxed",action="store_true")
    parser.add_argument("--synthetic-week",action="store_true",help="Test synthetic annual training in an isolated root")
    parser.add_argument("--calendar-sha256", required=True,
                        help="Reviewed SHA256 of approved.json (synthetic week) or pins.json")
    parser.add_argument("--browser",nargs=2,metavar=("NODE","BROWSER_CHECK"))
    a = parser.parse_args()
    if a.synthetic_week and not a.boxed:
        parser.error("--synthetic-week requires --boxed")
    if not re.fullmatch("[0-9a-f]{64}", a.calendar_sha256):
        parser.error("--calendar-sha256 must be a lowercase SHA256")
    assert a.scratch.is_dir()
    with tempfile.TemporaryDirectory(prefix="OFFLINE-NOT-APPROVED-", dir=a.scratch) as folder:
        root = Path(folder).absolute()
        if a.boxed:
            BOX.extend(all_binaries(a,root))
        db = root / "funds"
        idx = root / "indices"
        ctl = root / "selection"
        proof = root / "calendar"
        proof.mkdir()
        decision = a.calendar / "calendar/approved.json"
        if a.synthetic_week:
            # The local research calendar is the only real authorization in
            # this test. Its contents do not authorize a market data feed.
            frozen = decision.read_bytes()
            calendar_policy = json.loads(frozen)
            approved = digest(frozen)
            assert a.calendar_sha256 and approved == a.calendar_sha256
            assert calendar_policy["approved_ms"] <= time.time_ns() // 1_000_000
            assert not calendar_policy["market_display_permission"]
            pins = calendar_policy["versions"]
            assert "2025" in pins
            (proof / "approved.json").write_bytes(frozen)
        else:
            frozen = (a.calendar / "calendar/pins.json").read_bytes()
            assert digest(frozen) == a.calendar_sha256
            pins = json.loads(frozen)["versions"]
        assert {"2026", "2027"} <= set(pins) <= {"2025", "2026", "2027"}
        assert all(re.fullmatch("[0-9a-f]{64}", item) for item in pins.values())
        confirmed = []
        for year in pins:
            src = a.calendar / "calendar" / (year + ".json")
            shutil.copyfile(src, proof / src.name)
            confirmed += [k for k, v in get(src)["days"].items() if v]
        if not a.synthetic_week:
            approved = put(proof / "approved.json", {"schema":"cn.exchange.approval.v1", "versions":pins, "fixture_only":True})
        roster = {}
        with (a.monitor / "monitor.csv").open(encoding="utf-8-sig") as f:
            for row in csv.DictReader(f):
                roster[row["code"]] = {"kind":row["board"],"name":"模拟"+row["code"],"stratum":"fixture"}
        assert len(roster)==200
        roster_hash = put(root / "authorized-roster.json", roster)
        source = root/"approved-monitor.txt"
        shutil.copyfile(a.monitor/"monitor.txt", source)
        ephemeral = root / "synthetic.csv"
        ephemeral.write_text("code,date,nav\n")
        run([a.funds, "init", db, source, ephemeral])
        put(root / "selection-grant.json", {"roster_sha256":roster_hash,"fixture_only":True})
        ident = json.loads(run([a.daily, "identity", root]))
        series = ident["series"]
        universe = ident["roster_hash"]
        assert universe == digest(source.read_bytes())
        now = time.time_ns()//1000000
        zone = dt.timezone(dt.timedelta(hours=8))
        boundary = dt.datetime.fromtimestamp(now/1000, zone)
        today = boundary.date().isoformat()
        previous = max(d for d in confirmed if d < today)
        before = max(d for d in confirmed if d < previous)
        cfg = {"schema":"ml05.c5.grant.v1","scope":"forward","enabled":True,
            "series":series,"rule":ident["rule"],"plan":ident["plan"],"roster_hash":universe,
            "roster_sha256":roster_hash,"calendar_approval_sha256":approved,
            "auto_train":False,"auto_publish":False,"publish_forecasts":False,
            "approved_ms":now-60000,"expires_ms":now+86400000,"minimum_ready":1,"reference":token("approved"),
            "allow_internal":True,"allow_derived_display":True,"allow_confirmed_display":True,"source_name":"Offline synthetic fixtures",
            "tools":{v.name:{"path":str(v.resolve()),"sha256":digest(v.read_bytes())} for v in [a.funds,a.indices]},
            "fixture_only":True}
        put(root/"selection-grant.json",cfg)
        policy = {"scope":"forward","series":series,"source":"offline_contract","not_before_ms":now-60000,
            "expires_ms":now+86400000,"authorized":True,"derive":True,"display":True,"roster_verified":True,
            "authorization_reference":token("funds"),"roster_hash":universe,
            "baseline_hash":digest(ephemeral.read_bytes()),"fixture_only":True}
        put(db/"policy.json",policy)
        ix = {"schema":"ml10.grant.v1","scope":"forward","source":"offline_contract","series":series,
            "approved_ms":now-60000,"expires_ms":now+86400000,"allow_internal":True,"allow_derived_display":True,
            "policy_sha256":token("indices"),"ids":ident["ids"]}
        put(idx/"authorization.json",ix)
        (idx/"inbox").mkdir()
        code=sorted(roster)[0]
        def source_time(day):
            return int(dt.datetime.fromisoformat(day+"T15:00:00+08:00").timestamp()*1000)
        items=[]
        for key in ident["ids"]:
            for day in [before,previous]:
                ref=source_time(day)
                items.append({"day":day.replace("-",""),"id":key.split(":")[0],"basis":"bond" if ":" in key else "price",
                    "level":"101" if day==previous else "100","source_ms":ref,"first_visible_ms":ref+1000,
                    "received_ms":now-2900,"validated_ms":now-2600,"currency":"CNY","unit":"index_points",
                    "evidence":"official_final","expires_ms":now+86400000,"raw_sha256":token("raw"+day+key),"version":token("ix"+day+key)})
        wire=json.dumps({"schema":"ml10.level.v1","series":series,"source":"offline_contract","sequence":1,"items":items}, separators=(",",":"))
        deliver = a.indices.with_name("index-deliver")
        run([deliver,root],wire=wire)
        run([deliver,root],wire=wire)
        assert get(idx/"inbox/head.json")["sha256"]==digest(wire.encode())
        def nav_row(n, confirmed=True):
            event=now-9000+n
            return {"type":"nav","unit":"CNY_per_share","unit_verified":True,"confirmed":confirmed,"same_unit":True,
                "code":code,"date":previous,"source_version":token(n),"previous_source_version":"0"*64 if n==1 else token(n-1),
                "nav":"1.25" if n==1 else "1.28","return_pct":.5,"kind":"first" if n==1 else "revision",
                "first_verified":n==1,"first_visible_ms":event if n==1 else None,"effective_ms":event,
                "upstream_received_ms":now-8000+n,"upstream_verified_ms":now-7000+n,"proof_hash":token("nav"+str(n)),
                "action":"unknown","action_verified":False,"dividend":None,"split":None,"complete":True,"expires_ms":None}
        def post(n,rows):
            put(db/"inbox"/f"{n:012d}.json",{"scope":"forward","source":"offline_contract","source_sequence":n,"roster_hash":universe,"rows":rows})
        # An earlier verified disclosure need not be a trading-session NAV.
        closed = max((boundary.date()-dt.timedelta(days=i)).isoformat() for i in range(1,9)
                     if (boundary.date()-dt.timedelta(days=i)).weekday()>=5)
        civil = {**nav_row(1),"date":closed,"code":sorted(roster)[1],"nav":"1.1177","return_pct":None,"source_version":token("closed")}
        civil.pop("complete")
        civil.pop("expires_ms")
        rows=[nav_row(1),civil]
        if today in confirmed:
            rows.append({**nav_row(1),"date":today,"type":"actions","kind":"observation","source_version":token("no_action"),
                "action":"none","action_verified":True,"split":"1","dividend":"0","first_verified":False,
                "nav":None,"return_pct":None,"first_visible_ms":None,"expires_ms":now+86400000})
        post(1,rows)
        a1 = json.loads(run([a.daily,"sync",root]))
        assert a1["receipts"]==1 and not a1["flags"],a1
        latest = ctl/"public/current.json"
        reader=a.daily.with_name("style-daily-reader")
        reader_command=[reader,ctl/"public","check",root/"selection-grant.json"]
        print(run(reader_command).split('"')[1],"initial projection")
        initial=get(latest)
        read_policy_test(reader, ctl/"public",root,policy,a.browser)
        assert len(initial["funds"])==200 and initial["mode"]=="reference"
        assert initial["funds"][0]["anchor"]["value"]==1.25
        assert sum("anchor" in f for f in initial["funds"])==2
        assert initial["funds"][1]["barrier"]=="off_grid"
        assert initial["funds"][1]["anchor"]=={"date":closed,"value":1.1177}
        archive = ctl/"archive"/series
        labels=archive/"labels"/(previous.replace("-","")+".json")
        assert not (archive/"labels"/(closed.replace("-","")+".json")).exists()
        first=get(labels)["funds"][code]
        assert first["nav"]=="1.25"
        post(2,[nav_row(2)])
        replay=(db/"inbox/000000000002.json").read_text()
        run([a.funds,"ingest",db],wire=replay)
        run([a.funds,"ingest",db],wire=replay)
        a2 = json.loads(run([a.daily,"sync",root]))
        assert a2["receipts"]==2 and not a2["flags"]
        assert get(latest)["funds"][0]["anchor"]["value"]==1.28
        assert first==get(labels)["funds"][code]
        second=json.loads(run([a.funds,"export",db,today.replace("-","")]))
        if today in confirmed:
            assert second["funds"][code]["anchor"]["value"]==1.28
            assert second["funds"][code]["actions"]["verified"] is True
        assert second["latest_nav"][civil["code"]]["session"] is False
        assert second["blocked"][civil["code"]]=="non_session_nav_unaligned"
        assert civil["code"] not in second["funds"]
        assert second["head_sha256"]==get(ctl/"receipt-head.json")["head"]
        assert json.loads(run([a.daily,"sync",root]))["receipts"]==2
        plan=json.loads(run([a.daily,"agenda",root]))
        assert plan["market_open"]==(today in confirmed)
        assert len(plan["events"])==(13 if today in confirmed else 1)
        run([a.daily,"quotes",root],2,wire="{}")
        assert not (root/"trades").exists()
        slot=next((s for s in ["1030","1130","1430","1505"] if s>boundary.strftime("%H%M")),None)
        if slot and today in confirmed:
            prep=json.loads(run([a.daily,"prepare",root,slot]))
            assert prep["ready"]==today.replace("-","")+slot+"00"
            packet=get(archive/"sealed"/(prep["ready"]+".json"))["feed"]
            assert packet["funds"][code]["anchor"]["value"]==1.28
            assert packet["funds"][civil["code"]]["barrier"]=="off_grid"
            assert "indices" not in packet and "trade" not in packet["funds"][code]
        assert json.loads(run([a.daily,"stage",root],3))["status"]=="blocked"
        assert not (ctl/"released").exists()
        run([a.daily,"decide",root],2)
        assert not (archive/"events").exists()
        assert (ctl/"public/failed.json").exists()
        assert '"reference"' in run(reader_command)
        assert json.loads(run([a.daily,"recover",root]))["receipts"]==2
        assert not (ctl/"public/failed.json").exists()
        run(reader_command)
        assert first==get(labels)["funds"][code]
        put(db/"policy.json",{**policy,"display":False})
        run(reader_command,1)
        put(db/"policy.json",policy)
        run(reader_command)
        bad={**cfg,"enabled":False}
        put(root/"selection-grant.json",bad)
        run([a.daily,"sync",root],2)
        run(reader_command,1)
        put(root/"selection-grant.json",cfg)
        if a.synthetic_week:
            assert a.boxed and cfg["fixture_only"] and policy["fixture_only"]
            assert cfg["auto_publish"] is False and cfg["publish_forecasts"] is False
            # Generate a full 254-session footprint locally. The clock and the
            # agency's calendar are genuine, all NAV and index levels are fake.
            first_at = time.time_ns() // 1_000_000
            days = sorted(d for d in confirmed if source_time(d) < first_at - 60_000)[-254:]
            assert len(days) == 254 and before in days and previous in days
            assert before != days[-1] and approved == digest((proof/"approved.json").read_bytes())
            history = []
            for i, date in enumerate(days):
                if date == previous:
                    continue
                record = {**nav_row(1), "date":date, "kind":"observation",
                          "source_version":token("past-"+date), "first_visible_ms":None,
                          "first_verified":False, "proof_hash":token("verified-"+date),
                          "nav":f"{1.1+(i % 17)*.001:.4f}", "return_pct":(i%17 - 8)/40}
                history.append(record)
            post(3, history)
            sequence = 1
            backlog = []
            def deliver_rows(rows):
                nonlocal sequence
                for offset in range(0, len(rows), 120):
                    sequence += 1
                    packet = {"schema":"ml10.level.v1", "series":series, "source":"offline_contract",
                              "sequence":sequence, "items":rows[offset:offset+120]}
                    run([deliver,root],wire=json.dumps(packet,separators=(",",":")))
            for i, date in enumerate(days):
                if date in (previous, before):
                    continue
                for k, key in enumerate(ident["ids"]):
                    s = source_time(date)
                    record = {"id":key.split(":")[0], "day":date.replace("-",""),
                              "basis":"bond" if ":" in key else "price", "currency":"CNY",
                              "level":f"{100 + ((i+1)*(k+3)%97)/500:.4f}", "unit":"index_points",
                              "source_ms":s, "first_visible_ms":s+1000, "received_ms":first_at-2600,
                              "validated_ms":first_at-2200, "expires_ms":first_at+86400000,
                              "evidence":"official_final", "raw_sha256":token("raw"+date+key),
                              "version":token("ix"+date+key)}
                    backlog.append(record)
            # Omit a single price observation near the end. Both the return
            # and its next close-to-close interval become unusable.
            omit = next(i for i, row in enumerate(backlog)
                        if row["id"]=="sz399006" and row["day"]==days[-4].replace("-",""))
            later = backlog.pop(omit)
            deliver_rows(backlog)
            train_flags = {**cfg,"auto_train":True}
            put(root/"selection-grant.json", train_flags)
            def inspect_fit(expected):
                result = json.loads(run([a.daily,"stage",root]))
                assert result["receipts"]==3 and not result["flags"]
                response=get(idx/"out/history.json")
                assert response["status"]=="ready" and response["valid_rows"]==expected
                assert response["calendar_approval_sha256"]==approved
                assert response["calendar_versions"]=={d[:4]:pins[d[:4]] for d in days}
                assert len(response["omitted"])==252-expected
                assert result["window_end"]==days[-1].replace("-","")
                assert result["last_features_day"]==result["window_end"]
                assert result["missing_tail_sessions"]==0 and result["fit"]=={"ok":1,"history_short":199}
                assert not (ctl/"released").exists()
                docs=[get(file) for file in ctl.glob("candidates/*/*/manifest.json")]
                model=next(m for m in docs if m["hash"]==result["candidate"])
                assert model["sessions"]==expected and model["max_day"]==result["window_end"]
                assert model["ready"]==1 and model["sealed_ms"]>=model["training_ms"]>=first_at
                return model
            old=inspect_fit(250)
            deliver_rows([later])
            complete=inspect_fit(252)
            assert complete["id"]!=old["id"] and complete["sealed_ms"]>old["sealed_ms"]
            assert inspect_fit(252)==complete
            assert get(labels)["funds"][code]==first
            assert len(list(archive.glob("labels/*.json")))==1
            assert get(proof/"approved.json")==calendar_policy
            assert not (ctl/"released").exists() and not (archive/"events").exists()
            put(root/"selection-grant.json",cfg)
            print("OFFLINE weekly review OK: 254 sessions, 3048 synthetic levels, 250 -> 252, no first-label backfill or publication.")
        # A changed annual grant cannot reactivate even an older derivative.
        put(proof/"approved.json",{"schema":"cn.exchange.approval.v1","versions":{"2026":token("altered")}})
        run(reader_command,1)
        assert json.loads(run([a.daily,"sync",root],3))["status"]=="blocked"
        n, observations = (3,3048) if a.synthetic_week else (2,24)
        print(f"OFFLINE 07+10+05 assembly OK: 200 funds, {n} immutable NAV batches, {observations} synthetic index levels, first preserved, civil NAV isolated, revocation, no release.")
if __name__=="__main__":
    main()
