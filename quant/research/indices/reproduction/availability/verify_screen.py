"""Verify domestic windows with the public history and synthetic controls only.
Usage: python3 verify_screen.py DATA SCREEN QA_NAME [ELF_LOADER --library-path LIBRARIES].
"""
import csv
import json
from pathlib import Path
import subprocess
import sys

if not __debug__ or len(sys.argv) < 4:
    raise SystemExit(__doc__)
data, program = (Path(s).resolve(strict=True) for s in sys.argv[1:3])
name = sys.argv[3]
if not name.replace("-", "").isalnum():
    raise ValueError("unsafe name")
out = data / "qa" / name
if out.parent.is_symlink():
    raise ValueError("unsafe parent")
out.mkdir(parents=True, exist_ok=False)
fixture = out / "synthetic"
fixture.mkdir()
calls = 0

def screen(path, d, w, cap, code=0):
    global calls
    proc = subprocess.run([*sys.argv[4:], program, path, d, str(w), str(cap)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    calls += 1
    assert proc.returncode == code, (proc.returncode, proc.stderr[:200])
    if code == 2:
        assert proc.stdout == b""
        return
    obj = json.loads(proc.stdout)
    assert obj["formal_eligible"] is False
    assert obj["through"] == d and obj["rows"] == w and obj["cap"] == cap
    return obj

with (data / "full" / "returns.csv").open(newline="") as fp:
    history = [r for r in csv.reader(fp) if r[0] <= "2026-12-25"]
assert len(history) == 638
counts = {}
for end,w,cap,ref in [
    ("2024-11-29",126,96,data / "alignment-v1" / "selection.csv"),
    ("2026-12-25",252,100,data / "full" / "groups.csv"),
]:
    real = screen(data / "full",end,w,cap)
    assert real["retained"] == cap and len(real["members"]) == 138
    rows = {m["id"]:m for m in real["members"]}
    with ref.open(newline="") as fp:
        before = list(csv.DictReader(fp))
    for m in before:
        member = rows[m["id"]]
        assert (member["cluster"] or "") == m["cluster"]
        assert (member["duplicate"] or "") == m["duplicate"]
        assert member["keep"] == bool(int(m["keep"]))
    assert {m["id"] for m in before if int(m["keep"])} == {k for k,v in rows.items() if v["keep"]}
    (out / (end + ".json")).write_text(json.dumps(real, sort_keys=True, indent=2) + "\n")
    n = const = 0
    for col in zip(*[r[1:] for r in history]):
        parsed = [float(v) if v else None for v in col]
        for j in range(w,len(parsed)+1):
            x = parsed[j-w:j]
            if None not in x:
                n += 1
                const += max(x) == min(x)
    assert not const
    counts[w] = n

ids = [f"sh{i:06d}" for i in range(1,9)]
catalog = "id,group,name\n" + "".join(f"{key},{'industry' if i==6 else 'broad'},x\n"
                                       for i,key in enumerate(ids))
(fixture/"catalog.csv").write_text(catalog)
head = "date," + ",".join(ids)
lines = []
for j, row in enumerate(history[:128]):
    r = (j % 9 - 4) * 1e-4
    lines.append(",".join(map(str,[row[0],0,0.001,0.01,-0.00022,r,r,r,-r if j!=1 else ""])))
def write(xs, title=head):
    (fixture/"returns.csv").write_text("\n".join([title,*xs]) + "\n")
end = history[126][0]
def synthetic(code=0):
    return screen(fixture,end,126,10,code)
write(lines)
base = synthetic()
assert base["retained"] == 2
assert [m["reason"] for m in base["members"]] == ["constant"]*4+["kept","duplicate","kept","missing"]
assert base["members"][5]["cluster"] == ids[4]
assert base["members"][6]["cluster"] == ids[6]
write(lines[:127])
assert synthetic()==base
write([lines[0].replace("0.001","0.333"),*lines[1:127],"unread-future-row"])
assert synthetic()==base
write(lines[1:127])
assert synthetic()==base
write(lines)
later = screen(fixture,history[127][0],126,10)
assert later["retained"] == 3 and later["members"][7]["cluster"] == ids[7]
assert later["training_sha256"] != base["training_sha256"]
write([lines[0],*lines[2:]])
synthetic(2)
write([lines[0],lines[0],*lines[2:]])
synthetic(2)
write(lines,head.replace(ids[4],ids[3]))
synthetic(2)
write(lines[:126])
synthetic(2)
for value in ["0.01x","NaN","inf","-1","-1.01","1e999"]:
    write([*lines[:10],lines[10].replace("0.001",value),*lines[11:]])
    synthetic(2)
write(lines)
screen(fixture,end,125,10,2)
screen(fixture,end,253,10,2)
screen(fixture,end,126,0,2)
screen(fixture,"2024-10-01",126,10,2)
(fixture/"catalog.csv").write_text(catalog+f"{ids[7]},broad,x\n")
synthetic(2)
(fixture/"catalog.csv").write_text(catalog)
print("PASS",calls,"invocations, rolling complete columns",counts,"constant",0)
