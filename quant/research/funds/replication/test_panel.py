"""Synthetic, offline. Compare signed-field conventions in two independent implementations."""
from datetime import datetime
from pathlib import Path
import csv
import json
import subprocess
import sys
import tempfile

from panel import FIELDS, read, sha, status
from replay_price import material


def run(cmd, bad=False):
    result = subprocess.run(cmd, capture_output=True, text=True)
    assert (result.returncode != 0) == bad, (result.stdout, result.stderr)
    return result.stdout


def cli(*arguments, bad=False):
    return run([sys.executable, "-B", str(Path(__file__).with_name("panel.py")), *arguments], bad)


def synthetic(d, value, change, note=""):
    stamp = datetime.fromisoformat(d + "T00:00:00+08:00")
    return dict(x=int(stamp.timestamp()) * 1000, y=value, equityReturn=change, unitMoney=note)


with tempfile.TemporaryDirectory() as target:
    p = Path(target)
    c = "100001"
    dates = ["2020-01-02", "2020-01-03", "2020-01-06"]
    code_list = p / "codes"
    code_list.write_text(c + "\n", encoding="ascii")
    base = p / "raw" / c
    base.mkdir(parents=True)
    rows = [synthetic(dates[0], 1, 88), synthetic(dates[1], 1.05, 5),
            synthetic(dates[2], 0.525, 0, "拆分")]
    data = {"fS_code": c, "Data_netWorthTrend": rows,
            "Data_fluctuationScale": {"categories": [], "series": []}}
    body = "".join("var " + k + " = " + json.dumps(v, ensure_ascii=False) + ";" for k, v in data.items()).encode()
    h = sha(body)
    (base / "latest").write_text(h)
    (base / (h + ".js")).write_bytes(body)
    (base / (h + ".utc")).write_text("2020-01-10T00:00:00Z")
    dest = p / "replayed.csv"
    args = ["nav", code_list, p / "raw", dates[0], dates[-1]]
    assert cli(*args, dest).strip() == sha(dest.read_bytes())
    cli(*args, dest, bad=True)
    run([sys.argv[1], p, code_list, "offline"])
    py, cpp = list(read(dest)), list(read(p / "train/nav.csv"))
    assert len(py) == len(cpp) == 3
    for a, b in zip(py, cpp):
        assert a.keys() == b.keys()
        for k in a:
            if k in ("nav", "adjusted_nav", "return_pct") and a[k]:
                assert float(a[k]) == float(b[k])
            else:
                assert a[k] == b[k]
    assert not py[0]["return_pct"] and py[-1]["event"] == "split"
    assert float(py[-1]["adjusted_nav"]) == 1.05
    assert all(i["pit"] == "0" for i in py)
    exceptions = p / "exceptions.csv"
    exceptions.write_text("code,reason\n100001,absent\n")
    cli(*args, p / "invalid.csv", "--missing", exceptions, bad=True)
    assert not (p / "invalid.csv").exists()
    exceptions.write_text("code,reason\n100002,not_available\n")
    code_list.write_text(c + "\n100002\n")
    cli(*args, p / "incomplete.csv", bad=True)
    assert not (p / "incomplete.csv").exists()
    cli(*args, p / "documented.csv", "--missing", exceptions)
    assert (p / "documented.csv").read_bytes() == dest.read_bytes()
    code_list.write_text(c + "\n")
    (base / (h + ".js")).write_bytes(b"damaged")
    cli(*args, p / "broken.csv", bad=True)
    assert not (p / "broken.csv").exists()
    assert status(None) == "missing"
    cases = [(["1", "2", "1", "2", "0", "0"], "zero_range_conflict"),
             (["1"] * 4 + ["0", "0"], "reported_zero"),
             (["1"] * 4 + ["0", "1"], "contradiction"),
             (["1"] * 4 + ["10", "11"], "positive_volume"),
             (["1"] * 4 + ["10", "12"], "amount_inconsistent"),
             (["1", "1", "0", "1", "1", "1"], "invalid_or_incomplete")]
    assert all(status(a) == expected for a, expected in cases)
    roster, cal = p / "roster.csv", p / "calendar.csv"
    roster.write_text("code,market,board\n100001,sz,ETF\n100002,sz,LOF\n")
    cal.write_text("date\n" + "\n".join(dates) + "\n")
    folder = p / "inputs" / "sz100001"
    folder.mkdir(parents=True)
    source = b"synthetic-only"
    (folder / "source").write_bytes(source)
    with (folder / "data.csv").open("w", newline="") as fd:
        writer = csv.writer(fd)
        writer.writerow(["date", *FIELDS])
        writer.writerow([dates[0], *cases[0][0]])
        writer.writerow([dates[-1], *cases[3][0]])
    meta = dict(url="https://finance.sina.com.cn/realstock/company/sz100001/hisdata_klc2/klc_kl.js", hash=sha(source),
                normalized_sha256=sha((folder / "data.csv").read_bytes()), at="2020-01-10T00:00:00Z")
    (folder / "version.json").write_text(json.dumps(meta))
    assert material("sz100001", folder)[1] == source
    try:
        material("sz100002", folder)
    except ValueError:
        pass
    else:
        raise AssertionError("cross-symbol evidence accepted")
    args = ["market", roster, cal, p / "inputs"]
    cli(*args, p / "prices.csv")
    bars = list(read(p / "prices.csv"))
    assert [r["status"] for r in bars] == ["zero_range_conflict", "missing", "positive_volume"] + ["source_missing"] * 3
    assert all(r["suspension"] == "unknown" for r in bars)
    (folder / "data.csv").write_text("changed")
    cli(*args, p / "changed.csv", bad=True)
    assert not (p / "changed.csv").exists()
    print("NAV, date windows, market status, integrity and no-replace checks passed")
