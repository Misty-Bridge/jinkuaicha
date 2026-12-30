"""Offline CNI September reports. Never reads fund, model, outcome or account data.

Use Python 3.10+ and openpyxl 3.1.5. The reference inputs are in a private
research directory. A new export is opt-in; the default only checks it.
"""
import argparse
import csv
import hashlib
import io
import json
import re
from datetime import datetime
from decimal import Decimal as D, ROUND_HALF_UP
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin, control
from urllib.parse import urljoin
from xml.etree import ElementTree as ET
from zipfile import ZipFile

import openpyxl

ORIGIN = "https://www.cnindex.com.cn/zh_information/market_information/"
PRICE = study_pin("price_manifest")
NS = "{http://schemas.openxmlformats.org/spreadsheetml/2006/main}"
REPORTS = {
    2020: ("2020/index_1.html?act_menu=2", "2020-10-03",
           study_pin("cni_2020_listing"),
           study_pin("cni_2020_report"), control("cni_2020_top_sum")),
    2024: ("2024y/?act_menu=2", "2024-10-15",
           study_pin("cni_2024_listing"),
           study_pin("cni_2024_report"), control("cni_2024_top_sum")),
}
FACTOR = "sz399006"


def check(yes, message):
    if not yes:
        raise ValueError(message)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def verified(path, expected):
    data = path.read_bytes()
    check(sha(data) == expected, "source changed: " + path.name)
    return data


def receipt(path, key, url):
    raw = verified(path, key)
    wire = Path(str(path) + ".receipt.json").read_bytes()
    doc = json.loads(wire)
    check(doc["url"] == url and doc["sha256"] == key and doc["status"] == 200 and
          doc["size"] == len(raw) and doc["commercial_permission"] is False and
          doc["recognized_format"] is True and doc["published_at"] is None, "source receipt")
    clocks = [datetime.fromisoformat(doc[k]) for k in ("start", "received_at", "validated_bytes_at")]
    check(all(c.tzinfo for c in clocks) and clocks == sorted(clocks), "receipt chronology")
    return raw, {"file": path.name, "url": url, "sha256": key, "receipt_sha256": sha(wire),
                 "received_at": doc["received_at"]}


def month_end(data):
    base = data / "extra/v1/price"
    doc = json.loads(verified(base / "manifest.json", PRICE))
    check(doc["formal_eligible"] is False and doc["evidence"] == "retrospective", "history scope")
    cni = next(q for q in doc["series"] if q["id"] == FACTOR)
    check(cni["source_code"] == "399006" and cni["basis"] == "price" and
          cni["source"].startswith("https://hq.cnindex.com.cn/"), "issuer identity")
    table = verified(base / "levels.csv", doc["sha256"]["levels.csv"])
    rows = list(csv.DictReader(io.StringIO(table.decode("utf-8-sig"))))
    dates = [r["date"] for r in rows]
    check(dates == sorted(set(dates)), "price order")
    return {y: next((x["date"], D(x[FACTOR])) for x in reversed(rows)
                    if x["date"].startswith(f"{y}-09-")) for y in REPORTS}


def worksheet(raw, year):
    # Never update linked data or run a formula. Compare the cached cells
    # parsed by openpyxl to literal OOXML text and decimal number strings.
    with ZipFile(io.BytesIO(raw)) as z:
        shared = ET.fromstring(z.read("xl/sharedStrings.xml"))
        strings = ["".join(t.text or "" for t in node.iter(NS + "t")) for node in shared]
        xml = ET.fromstring(z.read("xl/worksheets/sheet1.xml"))
    cells, formula = {}, set()
    for c in xml.iter(NS + "c"):
        addr, kind = c.attrib["r"], c.get("t", "n")
        if c.find(NS + "f") is not None:
            formula.add(addr)
        v = c.findtext(NS + "v")
        if v is None:
            continue
        check(addr not in cells, "duplicate cell")
        if kind == "s":
            cells[addr] = strings[int(v)]
        elif kind == "str":
            cells[addr] = v
        elif kind == "n":
            cells[addr] = D(v)
    check(formula == ({"J2"} if year == 2020 else set()), "unexpected formula cells")
    book = openpyxl.load_workbook(io.BytesIO(raw), read_only=True, data_only=True, keep_links=False)
    try:
        check(book.sheetnames == ["创业板指"], "wrong series")
        cross = {}
        for row in book.active.iter_rows(max_row=38, max_col=10):
            for c in row:
                if c.value is not None:
                    cross[c.coordinate] = D(str(c.value)) if c.data_type == "n" else c.value
    finally:
        book.close()

    def value(addr):
        check(addr in cells and cells[addr] == cross.get(addr), "reader mismatch at " + addr)
        return cells[addr]
    return value


def pct(x, digits):
    check(isinstance(x, D) and x.is_finite() and D(0) < x <= D(100) and
          x.quantize(D(1).scaleb(-digits)) == x, "unexpected percentage value")
    return format(x, f".{digits}f"), format(x / 100, f".{digits+2}f")


def extract(data, year, close):
    page, posted, h1, h2, expected_total = REPORTS[year]
    here = data / "industry/official-weights"
    html, listing = receipt(here / f"market{year}.html", h1, ORIGIN + page)
    text = html.decode("utf-8-sig")
    title = f"创业板指数运行月报（{year}年9月）"
    check(text.count(title) == 1, "missing or ambiguous listing")
    left, right = text.split(title)
    target = re.findall(r"downLoadFile\('(\./\d+/P\d+\.xlsx)'\)", left)[-1]
    check(re.search(r"\d{4}-\d\d-\d\d", right[:450])[0] == posted, "listing date")
    raw, xlsx = receipt(here / f"cnindex-{year}09.xlsx", h2, urljoin(listing["url"], target))
    val = worksheet(raw, year)
    for cell, wanted in {"J2": f"{year}年9月", "J3": "指数运行月报", "A4": "399006 创业板指数",
                         "G6": "本月收盘", "J13": 100, "G13": "样本公司数量",
                         "G14": "行业表现", "G15": "行业", "H15": "公司数量", "I15": "权重%",
                         "G27": "权重前10名样本公司", "G28": "代码", "J28": "权重%"}.items():
        check(val(cell) == wanted, "incompatible report field " + cell)
    end, points = close
    check(end == f"{year}-09-30" and points.quantize(D(".01"), ROUND_HALF_UP) == val("J6"),
          "last close outside rounding tolerance")
    scope = [FACTOR, end[:7], posted]
    securities, industries = [], []
    codes = set()
    prior, total = D(100), D(0)
    for row in range(29, 39):
        code, w = val(f"G{row}"), val(f"J{row}")
        check(re.fullmatch(r"30[0-9]{4}", code) and code not in codes, "bad or duplicate stock")
        codes.add(code)
        check(w <= prior, "weight ranking")
        prior, total = w, total + w
        securities.append([*scope, row - 28, code, *pct(w, 4), f"G{row}", f"J{row}"])
    check(total == D(expected_total) and len(codes) == 10, "top 10 sum")
    count, weights, seen, omitted = 0, D(0), set(), 0
    for row in range(16, 27):
        label, n, w = (val(f"{k}{row}") for k in "GHI")
        check(re.fullmatch(r"[\u4e00-\u9fff]+", label) and label not in seen, "sector label")
        seen.add(label)
        if n == "-" or w == "-":
            check(n == w == "-", "inconsistent dash")
            fields = ["", "", "", "literal_dash"]
            omitted += 1
        else:
            check(n == int(n) and n > 0, "sector count")
            count, weights = count + int(n), weights + w
            fields = [int(n), *pct(w, 2), "reported"]
        industries.append([*scope, label, *fields, f"G{row}:I{row}"])
    check((count, weights, len(seen), omitted) == (100, D(100), 11, 3), "native sectors")
    summary = dict(listing=listing, report=xlsx, catalog_date=posted, publication_time=None,
                   formula_cache_only=year == 2020, factor=FACTOR, month=end[:7],
                   month_end_close_matches_to_two_decimals=True, reference_session=end,
                   constituent_effective_date=None, members=100, identified_members=10,
                   identified_pct=format(total, ".4f"), unidentified_pct_by_subtraction=format(100-total, ".4f"),
                   sector_rows=11, sectors_reported=8, missing_dashes=omitted, sector_pct=format(weights, ".2f"))
    return securities, industries, summary


def csv_bytes(header, rows):
    stream = io.StringIO(newline="")
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(header)
    writer.writerows(rows)
    return stream.getvalue().encode("utf-8")


def run(data, create):
    closes = month_end(data)
    a, b, reports = [], [], []
    for year in REPORTS:
        ar, br, summary = extract(data, year, closes[year])
        a.extend(ar)
        b.extend(br)
        reports.append(summary)
    common = ["factor", "report_month", "catalog_date"]
    files = {
        "top10.csv": csv_bytes([*common, "rank", "stock_code", "weight_pct", "weight_fraction",
                                "code_cell", "weight_cell"], a),
        "native_sectors.csv": csv_bytes([*common, "native_industry", "company_count", "weight_pct",
                                         "weight_fraction", "state", "source_range"], b)}
    manifest = dict(schema="ml10.cni.monthly.partial.v1", owner="CNI", sheet="创业板指",
                    eligible_for_model=False, eligible_for_live=False, redistribution_allowed=False,
                    coverage="two_monthly_reports_top10_only", use="retrospective_only",
                    reweight=False, mixed_classifications=False, full_constituent_weights=False,
                    reports=reports, price_panel_sha256=PRICE,
                    sha256={k: sha(v) for k, v in sorted(files.items())})
    files["manifest.json"] = (json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n").encode()
    key = sha(files["manifest.json"])
    files["manifest.sha256"] = (key + "  manifest.json\n").encode()
    out = data / "industry/cni-v1"
    if create:
        out.mkdir(exist_ok=False)
        for name, content in files.items():
            with (out / name).open("xb") as f:
                f.write(content)
    check(set(files) == {x.name for x in out.iterdir()}, "extra or missing files")
    for name, content in files.items():
        check((out / name).read_bytes() == content, "result mismatch " + name)
    print(json.dumps({"manifest": key, "reports": len(reports), "top_rows": len(a),
                      "sector_rows": len(b), "eligible_for_model": False}))


if __name__ == "__main__":
    params = argparse.ArgumentParser(description=__doc__)
    params.add_argument("data", type=Path, help="private indices data root")
    params.add_argument("--create", action="store_true", help="create cni-v1 once, never overwrite")
    args = params.parse_args()
    run(args.data, args.create)
