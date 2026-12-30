"""Offline check of locked source panels vs independent calendar and vendor.
Run on the external indices directory. No validation result changes the panel.
"""
if not __debug__:
    raise RuntimeError("verification requires assertions")
from pathlib import Path
from hashlib import sha256
import json, csv, sys
from decimal import Decimal
from collections import Counter

base=Path(sys.argv[1])
out=base/'extra'/'v1'
def digest(path):
    return sha256(path.read_bytes()).hexdigest()
def read(path):
    with path.open(encoding='utf8',newline='') as f:
        return list(csv.DictReader(f))
market=json.loads((base/'commodity'/'SHFECIIM.dat').read_text('utf8'))['ci_data']['data']
trading=[r[0][:4]+'-'+r[0][4:6]+'-'+r[0][6:] for r in market if '20180101'<=r[0]<='20261225']
vendor={r['date']:r for r in read(base/'full'/'levels.csv')}
assert len(trading)==len(set(trading))
for panel in ['price','total','bond']:
    d=out/panel
    m=json.loads((d/'manifest.json').read_text('utf8'))
    for f,h in m['sha256'].items():
        assert digest(d/f)==h
    excluded=read(d/'excluded.csv')
    levels=read(d/'levels.csv')
    returns=read(d/'returns.csv')
    assert trading==[x['date'] for x in levels]==[x['date'] for x in returns]
    print(panel,digest(d/'manifest.json'),Counter(r['date'] for r in excluded))
    for row in m['series']:
        i=row['id']
        code=row['source_code']
        cni=code.startswith('399')
        src=base/'extra'/('csi300.json' if code=='000300' else ('cni' if cni else 'csi')+code+'.json')
        assert digest(src)==row['input_sha256']
        x=json.loads(src.read_text('utf8'),parse_float=Decimal)['data']
        if cni:
            raw={r[0]:r[x['item'].index('close')] for r in x['data']}
        else:
            raw={r['tradeDate'][:4]+'-'+r['tradeDate'][4:6]+'-'+r['tradeDate'][6:]:r['close'] for r in x}
        assert set(raw)-set(trading)=={r['date'] for r in excluded if r['id']==i}
        previous=None
        diffs=[]
        for k,day in enumerate(trading):
            assert Decimal(levels[k][i])==raw[day]
            if previous is None:
                assert returns[k][i]==''
            else:
                assert abs(Decimal(returns[k][i])-(raw[day]/previous-1))<Decimal('1e-14')
            previous=raw[day]
            if day in vendor and i in vendor[day]:
                diff=abs(previous-Decimal(vendor[day][i]))
                if diff>0:diffs.append((diff,day))
        if diffs:
            print(i,'nonidentical',len(diffs),'max points',max(diffs),'examples',diffs[:3])
    print(len(levels),'days',len(m['series'])*(len(levels)-1),'return cells passed')
