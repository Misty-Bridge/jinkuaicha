"""Offline reference checks on already archived scenario files only.
Do not access any later market dates, fund-level prices, returns or labels.
"""
if not __debug__:
    raise RuntimeError("verification requires assertions")
import csv
import hashlib
import json
from pathlib import Path
import sys
import numpy as np
import pandas as pd
from scipy.sparse.csgraph import connected_components

root=Path(sys.argv[1])
out=root/'alignment-v1'
m=json.loads((out/'manifest.json').read_text('utf8'))
assert not m['formal_eligible'] and m['received_ms'] is None
for field,base in [('input_sha256',root),('output_sha256',out)]:
    for name,digest in m[field].items():
        assert hashlib.sha256((base/name).read_bytes()).hexdigest()==digest

def read(path):
    return pd.read_csv(path,index_col=0,parse_dates=[0],float_precision='round_trip').sort_index()
sh='Asia/Shanghai'
ny='America/New_York'
daily=read(root/'full/returns.csv').loc[:'2026-12-25']
external=read(root/'full/external.csv').loc[:'2026-12-25']
actual=read(out/'cny_returns.csv')
local=read(out/'local_returns.csv')
audit=pd.read_csv(out/'asof.csv')
decision=pd.DataFrame({'cut':(daily.index+pd.Timedelta(hours=15,minutes=5)).tz_localize(sh)})
assert len(decision)==len(actual) and len(audit)==3*len(actual)
assert np.array_equal(actual.index,daily.index)

# Explicit 10-calendar-day delay. Raw H.10 data are retrospective scenarios.
# Independent of C++'s schedule construction: seek among observations; any
# missing expected non-holiday will make this disagree with the strict join.
fx=external[['DEXCHUS','DEXHKUS']].dropna().reset_index()
fx['ready']=(fx.date+pd.Timedelta(days=10)).dt.tz_localize(sh)
fix=pd.merge_asof(decision,fx,left_on='cut',right_on='ready',direction='backward')
count=0
for i in ('SP500','NASDAQCOM','hkHSI'):
    hk=i=='hkHSI'
    rows=audit[audit.id==i].reset_index(drop=True)
    q=external[[i]].dropna().reset_index()
    halves=('20240209 20241224 20241231 20250128 20251224 20251231 20260216 20261224' if hk
            else '20240703 20241129 20241224 20250703 20251128 20251224 20261127 20261224').split()
    hours=np.where(q.date.dt.strftime('%Y%m%d').isin(halves),12 if hk else 13,16)
    q['ready']=(q.date+pd.to_timedelta(hours,unit='h')+
                pd.Timedelta(minutes=15 if hk else 5)).dt.tz_localize('Asia/Hong_Kong' if hk else ny).dt.tz_convert(sh)
    selected=pd.merge_asof(decision,q,left_on='cut',right_on='ready',direction='backward')
    assert (selected.date.isna()==(rows.status=='missing_market')).all()
    valid=selected.date.notna()
    assert (selected.date[valid].dt.strftime('%Y-%m-%d')==rows.local_day[valid]).all()
    assert (selected.ready[valid]==pd.to_datetime(rows.level_proxy_bj[valid],utc=True)).all()
    assert (fix.date.dt.strftime('%Y-%m-%d')==rows.fx_day).all()
    assert (pd.to_datetime(rows.weekly_proxy_bj,utc=True)<=pd.to_datetime(rows.fx_proxy_bj,utc=True)).all()
    assert (pd.to_datetime(rows.fx_proxy_bj,utc=True)<=decision.cut).all()
    cny=selected[i]*fix.DEXCHUS/(fix.DEXHKUS if hk else 1)
    np.testing.assert_allclose(cny,rows.cny_level,rtol=2e-15,equal_nan=True)
    np.testing.assert_allclose(cny.pct_change(fill_method=None),actual[i+'_CNY10'],rtol=0,atol=2e-15,equal_nan=True)
    np.testing.assert_allclose(selected[i].pct_change(fill_method=None),local[i],rtol=0,atol=2e-15,equal_nan=True)
    count+=len(rows)
    print(i,'aligned',valid.sum(),'missing',(~valid).sum(),'no new session',selected.date.diff().eq(pd.Timedelta(0)).sum())

# Freeze at the declared pre-test training cutoff, not the latest observed data.
screen=pd.read_csv(out/'selection.csv',index_col='id')
x=daily.loc[:'2024-11-29'].tail(126)
family=pd.read_csv(root/'full/catalog.csv',index_col='id').group
assert len(x)==126 and x.index[0]==pd.Timestamp('2024-05-28')
assert set(screen.index)==set(x)
eligible=x.dropna(axis=1)
eligible=eligible.loc[:,eligible.std()>0]
links=eligible.corr()
same=family[eligible.columns].to_numpy()
links=links.where(same[:,None]==same[None,:],0.0)
_,lab=connected_components(links.to_numpy()>=.9,directed=False)
covered=[i for i in screen.index if i in links.index]
for j,i in enumerate(eligible.columns):
    assert screen.loc[i,'cluster']==min(eligible.columns[lab==lab[j]])
    dup=next((k for k in covered if k<i and screen.loc[k,'duplicate']==k and links.loc[i,k]>=.995),i)
    assert screen.loc[i,'duplicate']==dup
candidates=[i for i in covered if screen.loc[i,'duplicate']==i]
chosen=[]
while candidates and len(chosen)<96:
    score=links.loc[candidates,chosen].max(axis=1).clip(lower=0).fillna(0)
    i=score.idxmin()
    candidates.remove(i)
    chosen.append(i)
assert set(chosen)==set(screen.index[screen.keep==1])
print('clock comparisons',count,'screen',len(chosen),'pandas',pd.__version__)
