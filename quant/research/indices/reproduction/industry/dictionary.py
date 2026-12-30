"""Offline, retrospective only. No network, portfolio inputs, scores or model."""
from pathlib import Path
from datetime import datetime
import csv
import io
import json
import re
import sys
from hashlib import sha256


def check(ok, where):
    if not ok:
        raise ValueError(where)


def hashed(path, pin):
    data = path.read_bytes()
    check(sha256(data).hexdigest() == pin, path.name)
    return data


def write_once(path, data):
    if path.exists():
        check(path.read_bytes() == data, str(path))
    else:
        with path.open("xb") as f:
            f.write(data)
    return sha256(data).hexdigest()


def csv_bytes(records):
    out = io.StringIO(newline="")
    w = csv.DictWriter(out, fieldnames=list(records[0]), lineterminator="\n")
    w.writeheader()
    w.writerows(records)
    return out.getvalue().encode()


def dictionary(root):
    import prepare_2020 as helper
    codepin = sha256(Path(helper.__file__).read_bytes()).hexdigest()
    rule, rule_source = helper.input_check(root/"raw", "201210")
    source = root/"2019-raw/2019Q4.pdf"
    pin = "c7a85040406ab9832ed6e1a531ac0ac09399c022d8aaf28a109b8aa0d6a6ea14"
    hashed(source, pin)
    rec = json.loads(source.with_suffix(".pdf.receipt.json").read_bytes())
    check(rec["url"] == "https://www.csrc.gov.cn/csrc/c100103/c1451996/1451996/files/1616066676808_31329.pdf"
          and rec["sha256"] == pin and rec["status"] == 200 and rec["publication_date"] == "2020-01-10"
          and datetime.fromisoformat(rec["start"]) <= datetime.fromisoformat(rec["received_at"]) <=
          datetime.fromisoformat(rec["validated_bytes_at"]), "issuer")
    # The section name of division 80 is clipped in the printed cell on
    # PDF p.88. The 2012 classification, printed p.63, places it in O.
    helper.dates["2019Q4"] = ("2019-12-31", "2020-01-10", 90, 3770)
    helper.clipped[("2019Q4", 88, 18)] = "80"
    lookup = helper.extract("2019Q4", source)
    inferred = [k for k in lookup if lookup[k]["section_evidence"] != "printed"]
    check(len(inferred)==1 and lookup[inferred[0]]["section"]=="O", "rule exception")
    check(len(lookup) == 3770 and all(re.fullmatch(r"[0-9]{6}", k) for k in lookup), "identifiers")
    meta = {"issuer":rec,"issuer_announcement":"https://www.csrc.gov.cn/csrc/c100103/c1451996/content.shtml",
            "rule":rule_source, "reused_parser_sha256":codepin, "pages":90, "symbols":len(lookup),
            "sections":19,"divisions":81,"exception":inferred,"section_rule":"CSRC 2012",
            "usage":"ex_post_only", "source_first_visible_ms":None, "commercial_permission":False,
            "extractors":{"pdfplumber":helper.pdfplumber.__version__,"pypdf":helper.pypdf.__version__}}
    return [lookup[k] for k in sorted(lookup)], meta


def main(root, dest):
    records, meta = dictionary(root)
    dest.mkdir(exist_ok=True)
    meta["csv_sha256"] = write_once(dest/"2019Q4.csv", csv_bytes(records))
    print(meta["csv_sha256"], write_once(dest/"2019Q4.json",
          (json.dumps(meta, sort_keys=True, indent=2) + "\n").encode()))


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
