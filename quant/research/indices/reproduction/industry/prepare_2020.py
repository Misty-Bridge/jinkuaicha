"""QA-only preparation of two archived CSRC grids. No network or model inputs.

Usage: python -X utf8 prepare_2020.py INPUT_DIRECTORY NEW_OUTPUT_DIRECTORY
Requires pdfplumber and pypdf only for local extraction / independent checking.
"""
import csv
import hashlib
import json
import os
import re
import sys
from bisect import bisect_left
from datetime import date, datetime, timedelta, timezone
from pathlib import Path

import pdfplumber
import pypdf

sources = {
    "201210": (
        "https://www.csrc.gov.cn/csrc/c101864/c1024632/content.shtml",
        "https://www.csrc.gov.cn/csrc/c100024/c1492226/1492226/files/5f2288e304bf41bc9238c19bcfbdd0af.pdf",
        "d603d98c80d9c1bfd76be87e8d44c8fa04ac0bc078a5d28435f875042ee86dd3"),
    "2020Q2": (
        "https://www.csrc.gov.cn/csrc/c100103/c1451994/content.shtml",
        "https://www.csrc.gov.cn/csrc/c100103/c1451994/1451994/files/1616066674038_28028.pdf",
        "84e1e0382561a4627c6ad7076a57b1d3b51e88192f19b898db0bccaaed10a546"),
    "2020Q3": (
        "https://www.csrc.gov.cn/csrc/c100103/c1447171/content.shtml",
        "https://www.csrc.gov.cn/csrc/c100103/c1447171/1447171/files/1616066672849_81070.pdf",
        "8fd171823b3593fe0407fa3f8d83caf6809bff0e5a0c89af93e20743745784cb")}
dates = {"2020Q2": ("2020-06-30", "2020-07-14", 93, 3878),
         "2020Q3": ("2020-09-30", "2020-11-05", 96, 4025)}
# Manually verified against 201210.pdf, PDF pages 68..74, printed 57..63.
# Code ranges only. Do not infer industry from a company or product name.
limits = (5, 12, 43, 46, 50, 52, 60, 62, 65, 69, 70, 72, 75, 78, 81, 82, 84, 89, 90)
sections = "ABCDEFGHIJKLMNOPQRS"
pages = (68, 68, 69, 71, 71, 71, 72, 72, 73, 73, 73, 73, 73, 74, 74, 74, 74, 74, 74)
header = "门类名称及代码 行业大类代码 行业大类名称 上市公司代码 上市公司简称".split()
clipped = {("2020Q2", 91, 4): "80", ("2020Q3", 64, 41): "44",
           ("2020Q3", 93, 1): "75", ("2020Q3", 94, 26): "80"}
code_re = re.compile(r"(?<!\d)[0-9]{6}(?!\d)")
div_re = re.compile(r"(?<!\d)[0-9]{2}(?!\d)")


def check(value, reason):
    if not value:
        raise ValueError(reason)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def input_check(folder, label):
    announcement, url, digest = sources[label]
    doc = folder / (label + ".pdf")
    receipt = json.loads((folder / (label + "-attempt1.json")).read_bytes())
    check(receipt["url"] == url and receipt["sha256"] == digest == sha(doc), label + " origin")
    check(receipt["start_ms"] <= receipt["received_ms"] and receipt["curl_exit"] == 0, label + " clocks")
    return doc, {**receipt, "announcement": announcement}


def extract(label, file):
    quarter, published, count, expected = dates[label]
    next_day = (date.fromisoformat(published) + timedelta(days=1)).isoformat()
    reader = pypdf.PdfReader(str(file))
    symbols = {}
    ambiguous = set()
    with pdfplumber.open(file) as doc:
        check(len(doc.pages) == count == len(reader.pages), "page count")
        for p, page in enumerate(doc.pages, 1):
            tables = page.find_tables()
            check(len(tables) == 1, (p, "layout"))
            grid = tables[0].extract()
            check(grid[0] == header, (p, "title"))
            # Independent text engine reads the same codes and every division
            # transition aligned with a six-digit stock code on that row.
            lines = [t for t in reader.pages[p-1].extract_text().splitlines() if code_re.search(t)]
            check(len(lines) == len(grid) - 1, (p, "row count"))
            section = division = evidence = None
            for n, (line, row) in enumerate(zip(lines, grid[1:], strict=True), 1):
                raw, nd, title, symbol, nickname = row
                check(bool(title) == bool(nd) and bool(nickname), (p, n, "cell"))
                check(code_re.findall(line) == [symbol] and symbol not in symbols, (p, n, "security"))
                check(div_re.findall(line) == ([nd] if nd else []), (p, n, "division shift"))
                if nd:
                    division = nd
                check(division and 1 <= int(division) <= 90, (p, n, "division"))
                index = bisect_left(limits, int(division))
                if raw:
                    check(bool(nd), (p, n, "missing boundary"))
                    match = re.search(r"\(([A-S])\)$", raw)
                    if match:
                        section = match[1]
                        evidence = "printed"
                    else:
                        key = (label, p, n)
                        check(clipped.get(key) == division, (key, "unexpected clipped cell"))
                        ambiguous.add(key)
                        section = sections[index]
                        evidence = "division_rule"
                check(section == sections[index], (p, n, "section"))
                symbols[symbol] = dict(symbol=symbol, section=section, division=division, quarter_end=quarter,
                    announced_day=published, after_announcement_day=next_day, page=p, row=n,
                    section_evidence=evidence, rule_page=pages[index])
    check(ambiguous == {k for k in clipped if k[0] == label}, "cell geometry changed")
    check(len(symbols) == expected and len({x["division"] for x in symbols.values()}) == 81 and
          {x["section"] for x in symbols.values()} == set(sections), "span")
    return symbols


def main():
    folder, out = map(Path, sys.argv[1:])
    stage = out.with_suffix(".staging")
    check(not out.exists() and not stage.exists() and stage != out, "use a new output directory")
    inputs = {k: input_check(folder, k) for k in sources}
    extracted = {k: extract(k, inputs[k][0]) for k in dates}
    stage.mkdir()
    files, stats = {}, {}
    for k, data in extracted.items():
        target = stage / (k + ".csv")
        with target.open("x", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=list(next(iter(data.values()))), lineterminator="\n")
            w.writeheader()
            w.writerows(data[s] for s in sorted(data))
        files[target.name] = sha(target)
        stats[k] = {"symbols": len(data), "clipped_cells": sum(z[0] == k for z in clipped),
                    "rows_using_division_rule": sum(r["section_evidence"] == "division_rule" for r in data.values())}
    a, b = extracted.values()
    common = a.keys() & b.keys()
    stats["joint"] = {"both": len(common), "only_q2": len(a) - len(common), "only_q3": len(b) - len(common),
                      "section_difference": sum(a[k]["section"] != b[k]["section"] for k in common),
                      "division_difference": sum(a[k]["division"] != b[k]["division"] for k in common)}
    manifest = {"schema": "ml10.csrc.2020.v1", "sha256": files, "sources": {k: v[1] for k,v in inputs.items()},
                "scope": "retrospective_posthoc", "taxonomy": "CSRC 2012", "train": False, "formal_eligible": False,
                "historical_first_time": None, "includes_quarterly_labels": False, "stats": stats,
                "verified_at": datetime.now(timezone.utc).isoformat(timespec="milliseconds"),
                "extractors": {"pdfplumber": pdfplumber.__version__, "pypdf": pypdf.__version__}}
    path = stage / "manifest.json"
    path.write_bytes((json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode())
    (stage / "manifest.sha256").write_bytes((sha(path) + "  manifest.json\n").encode())
    print(json.dumps({"files": files, "stats": stats, "manifest": sha(path)}))
    os.rename(stage, out)


if __name__ == "__main__":
    main()
