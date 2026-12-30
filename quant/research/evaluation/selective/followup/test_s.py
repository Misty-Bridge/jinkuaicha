"""Isolated V3-S pre-truth threshold and cancellation checks."""
from pathlib import Path
import csv
import math
import subprocess
import sys
import tempfile


def sample(folder,name,header,rows):
    file=folder/name
    with file.open('x') as f:
        w=csv.writer(f,lineterminator='\n')
        w.writerow(header.split())
        w.writerows(rows)
    return file


def test_cpp(command):
    with tempfile.TemporaryDirectory() as work:
        p=Path(work)
        pts=[(0,0),(2,1),(math.nextafter(2.,3.),1.),(math.nextafter(2.,1.),1.),(5,2),(3,.01)]
        # Include exact equality, no quoted price, k=0, no five member quota.
        choices=[];ranks=[];forecasts=[];expected={}
        for i,(count,example) in enumerate([(6,pts),(4,pts[:4]),(5,[(1,1)]*5),(0,[])]):
            d=20240102+i
            ordered=sorted(range(count),key=lambda j:(example[j][1]-example[j][0],j))
            k=sum(m/max(1,q)>2 for m,q in example) if count>=5 else 0
            for j in range(count+1):
                c=str(510000+j)
                ok=j<count
                m,q=example[j] if ok else ('nan','nan')
                choices.append((d,c,'eligible' if ok else 'no_price',m))
                rank=ordered.index(j)+1 if ok else 0
                ranks.append((d,c,'ETF','all',count,rank))
                forecasts.append((d,c,q))
                answered=ok and m/max(1,q)>2
                expected[(d,c)]=tuple(map(int,(answered,k,ok and rank<=k,answered and count>=5)))
        a=sample(p,'a.csv','date code status m',choices)
        b=sample(p,'b.csv','date code board scope n rank_s0',ranks)
        c=sample(p,'c.csv','date code q',forecasts)
        call=[command,a,b,p/'z.csv',c]
        subprocess.run(call,check=True)
        with (p/'z.csv').open() as f:
            z=list(csv.DictReader(f))
        assert len(z)==len(expected)
        assert all(tuple(int(r[key]) for key in ('actual','z_k','s0_matched','z_selected'))==
                   expected[int(r['date']),r['code']] for r in z)
        assert subprocess.run(call,capture_output=True).returncode!=0
        bad=sample(p,'bad.csv','date code q',forecasts[:-1])
        assert subprocess.run([command,a,b,p/'badz.csv',bad],capture_output=True).returncode!=0
        assert subprocess.run([command,a,b,p/'dupe.csv',c,c],capture_output=True).returncode!=0
        print('threshold, no price, floor, board minimum, refusal, count, duplicate, incomplete, read-only passed')


def test_statistics():
    import numpy as np
    import pandas as pd
    from diagnosis_s import Pool,BlockSampler,composition,quota
    u=pd.DataFrame({'code':list('abcdef')*3,'date':np.repeat([20240102,20240103,20240104],6),
        'board':'ETF','eligible':True,'n':6,'k':4,'s0':[1,1,0,0,1,1]*3,
        'accept':([True,True,True,True,False,False]*2+[False]*6),
        'known':[False,True,False,True,True,False]+[True]*12,
        'wrong':[False,False,False,False,True,False]+[False]*12})
    n,k,z,b=quota(u)
    p=Pool(u,BlockSampler(3),'all')
    a=p.pair(b,z)
    assert a.k.tolist()==[4,4,0] and a.common_missing.tolist()==[1,0,0]
    assert a.lower_pp[0]==0 and a.upper_pp[0]==50
    assert np.isnan(a.scored_pp[2]) and np.isnan(a.complete_pp[0])
    mix,_=composition(u,b,z)
    assert np.isclose(mix['within_pp']+mix['mix_pp'],25)
    print('mixed missing, shared cancellation, empty day and exact additive decomposition passed')


if __name__=='__main__':
    if sys.argv[1]=='stats':test_statistics()
    else:test_cpp(sys.argv[1])
