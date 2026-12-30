"""Compare every attainable sector and endpoint with independent brute force."""
from itertools import product
import json
import random
import subprocess
import sys

def call(rows,fail=False):
    proc=subprocess.run([sys.argv[1]],input=''.join(json.dumps(r)+'\n' for r in rows),capture_output=True,text=True)
    assert proc.returncode==(2 if fail else 0),proc.stderr
    if fail:assert proc.stdout==''
    return [json.loads(line) for line in proc.stdout.splitlines()]

def brute(d):
    w=d['holdings_cents'];caps=d['caps_cents'];m=len(caps)
    sums=[];possible=[0]*len(w)
    lists=[[k for k in range(m) if mask&(1<<k)] for mask in d['allowed']]
    for choice in product(*lists):
        totals=[0]*m
        for i,k in enumerate(choice):totals[k]+=w[i]
        if any(t>v for t,v in zip(totals,caps)):continue
        sums.append(totals)
        for i,k in enumerate(choice):possible[i]|=1<<k
    if not sums:return dict(assignments=0)
    return dict(assignments=len(sums),min_cents=list(map(min,zip(*sums))),
                max_cents=list(map(max,zip(*sums))),possible=possible)

def row(w,c,a):return dict(holdings_cents=w,caps_cents=c,allowed=a)
rng=random.Random(120230)
cases=[row([1],[0],[1]),row([4,3,2],[4,5],[3,3,3]),row([1,1],[1,1],[3,3]),
       row([1000000000000001,1000000000000000],[1000000000000000,1000000000000001],[3,3])]
for _ in range(500):
    n=rng.randint(1,6);m=rng.randint(1,5)
    weights=[rng.randint(1,15) for _ in range(n)]
    caps=[rng.randint(0,24) for _ in range(m)]
    allowed=[rng.randint(1,(1<<m)-1) for _ in range(n)]
    cases.append(row(weights,caps,allowed))
results=call(cases)
assert len(results)==len(cases)
for d,r in zip(cases,results):assert r==brute(d),(d,r,brute(d))
all19=(1<<19)-1
assert call([row([1]*10,[10]*19,[all19]*10)])==[
    dict(assignments=19**10,min_cents=[0]*19,max_cents=[10]*19,possible=[all19]*10)]
for bad in [row([1],[1],[]),row([1],[1],[2]),row([True],[2],[1]),row([-1],[5],[1]),
            row([1],[-1],[1]),row([1.5],[5],[1]),row([0],[2],[1]),row([1]*11,[50],[1]*11),
            row([1],[1]*20,[1]),row([1],[1],[0]),row([2**63],[2**64],[1]),{},None]:
    call([bad],True)
print('504 brute-force checks, 19^10 cases by symmetry, 13 malformed inputs passed')
