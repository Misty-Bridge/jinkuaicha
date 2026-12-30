"""Independent local checks only. No remote data or clock extrapolation."""
if not __debug__:
    raise RuntimeError("verification requires assertions")
import csv
from decimal import Decimal
from hashlib import sha256
import json
from pathlib import Path
import sys

root = Path(sys.argv[1])
out = root / 'v1'
m = json.loads((out / 'manifest.json').read_text('utf8'))
def digest(path):
    return sha256(path.read_bytes()).hexdigest()
def table(path):
    with path.open(encoding='utf8', newline='') as f:
        return {r['date']: r for r in csv.DictReader(f)}
for path,h in m['sha256'].items():
    assert h == digest(out / path)
assert m['control_sha256'] == digest(root / 'official-day.dat')
assert m['grid_sha256'] == digest(root.parent / 'full/levels.csv')
ref = json.loads((root / 'official-day.dat').read_text('utf8'))['ci_data']
by_code = {i['INDEXENNAME']:i for i in ref['data']}
c = table(out/'levels.csv')
s = table(out/'settlement.csv')
r = table(out/'returns.csv')
assert list(c)==list(s)==list(r)==list(table(root.parent/'full/levels.csv'))
total = different = rate_count = 0
for item in m['series']:
    id = item['id']
    raw = root / (id+'.dat')
    assert item['input_sha256'] == digest(raw)
    rows = json.loads(raw.read_text('utf8'))['ci_data']['data']
    index = {t[0]:t for t in rows}
    total += len(rows)
    assert len(index)==len(rows)==item['points']
    assert index[ref['tradingday']][4]==by_code[id]['CLOSEPRICE']
    assert index[ref['tradingday']][8]==by_code[id]['SETTLEMENTPRICE']
    prev = None
    for day in c:
        a = index[day.replace('-','')]
        assert a[4]==c[day][id] and a[8]==s[day][id]
        different += a[4]!=a[8]
        if prev is not None:
            assert a[6] == prev and abs(Decimal(r[day][id])-(Decimal(a[4])/Decimal(prev)-1))<Decimal('1e-14')
            rate_count+=1
        else:
            assert r[day][id]==''
        prev=a[4]
print('source_points',total,'aligned',len(m['series'])*len(c),'distinct_close_vs_settlement',different,'verified_returns',rate_count,'manifest',digest(out/'manifest.json'))
