"""Offline CLI contract, exact decimal controls, exhaustive shared labels and optional LSAP."""
from collections import defaultdict
import csv
from fractions import Fraction
from pathlib import Path
import random
import subprocess
import sys
from tempfile import TemporaryDirectory

from reference import (METHODS, point, expected_counts, generic_matrix, solve_dense,
                       interval_witness, verify_certificate, enumerate_assignments)

if not __debug__:
    raise RuntimeError("assertions required")
cli=sys.argv[1:]
assignment=cli[-1:] == ['--assignment']
if assignment:
    cli.pop()

FIELDS='scope,date,board,code,price,estimate,nav,loss,z,s0,tail'.split(',')
COVER='scope,date,board,code,eligible'.split(',')
DATE=('20310107','20310108','20310210','20310401','20320401','20320405','20320406')
def build(scope,idx,p,v,n,flags):
    p0,v0=Fraction(p),Fraction(v)
    label=str(int((p0-v0)*(p0-Fraction(n))<=0)) if n else '-1'
    return [scope,DATE[idx],'X',f'{1+idx%2:06}',p,v,n,label,*[str((flags>>b)&1) for b in range(3)]]

def save(path,header,rows):
    with path.open('w',newline='',encoding='ascii') as f:
        w=csv.writer(f,lineterminator='\n')
        w.writerow(header)
        w.writerows(rows)

def read(path):
    with path.open('r',newline='',encoding='ascii') as f:
        yield from csv.DictReader(f)

rng=random.Random(620419)
fixed=[
    ('2','1','2',2),('4','2','3',1),
    ('0.7','1.4','0.70',7),('7e-1','1.4','',7),
    ('2.00000000000000000002','2','2.00000000000000000001',5),
    ('1.99999999999999999999','2.0','2',6),
    ('0004.0000','2.00','4',0),
]
records=[build('fixed',i,*values) for i,values in enumerate(fixed)]
for i in range(6):
    records.append(build('blind',i,'2','1','',i+1))
    records.append(build('common',i,'2','1',str(i+1),7))
    records.append(build('same',i,'3','2','3',i+1))
    records.append(build('neutral',i,'9','10',str(8+i),0))
for k in range(23):
    for i in range(1+k%6):
        price=rng.choice(['1','1.50000','2.500','3'])
        nav=rng.choice(['','1','1.5','2','2.5','3'])
        records.append(build('random'+str(k),i,price,'2',nav,rng.randrange(8)))
coverage=[r[:4]+['1'] for r in records]
coverage.extend([
    ['blind',DATE[6],'X','000009','0'],
    ['off',DATE[6],'X','000001','0'],
    ['fixed',DATE[0],'X','000003','0'],
])
rng.shuffle(coverage)
rng.shuffle(records)

with TemporaryDirectory() as folder:
    root=Path(folder)
    inp=root/'sample.csv'
    cov=root/'cover.csv'
    target=root/'out'
    def run(rows,output,ok=True,membership=None):
        save(inp,FIELDS,rows)
        cmd=[*cli,inp,output]
        if membership is not None:
            save(cov,COVER,membership)
            cmd.append(cov)
        done=subprocess.run(cmd,capture_output=True)
        assert (done.returncode==0)==ok and (ok or done.returncode==1),done.stderr
    run(records,target,membership=coverage)
    original={p.name:p.read_bytes() for p in target.iterdir()}
    run(records,target,False,coverage)
    assert original=={p.name:p.read_bytes() for p in target.iterdir()}
    second=root/'reordered'
    run(records[::-1],second,membership=coverage[::-1])
    assert original=={p.name:p.read_bytes() for p in second.iterdir()}
    groups=defaultdict(list)
    for row in read(inp):
        groups[row['scope']].append(point(row))
    groups['off']=[]
    board_blocks=[r for r in read(target/'groups.csv') if r['partition']=='board']
    assert len(board_blocks)==len(groups)*len(METHODS)
    indexed={(r['scope'],r['comparison']):r for r in board_blocks}
    checks=0
    for scope,block in groups.items():
        brute=enumerate_assignments(block)
        for method,extremes in brute.items():
            r=indexed[(scope,method)]
            assert extremes==(int(r['low']),int(r['high']))
            counts,v,coef=expected_counts(block,method)
            for k,count in counts.items():assert int(r[k])==count
            for upper in (False,True):verify_certificate(v,coef,r,upper)
            known=tuple(int(r[f]) for f in ('known_low','known_high'))
            witnesses=tuple(interval_witness(v,coef,upper)[0] for upper in (False,True))
            assert witnesses==known
            if assignment and v:assert solve_dense(generic_matrix(v),coef)==known
            if (METHODS[method][1] and r['a']!=r['b']) or r['a']=='0':
                assert all(r[k]=='' for k in ('quota','observed_pp','fixed_low_pp','fixed_high_pp','low_pp','high_pp'))
            checks+=1
    for mode in ('board','fund','quarter','month','row','date_board'):
        for row in read(target/'summary.csv'):
            if row['partition']==mode and row['scope']=='common' and row['comparison']=='S0-Z':
                assert int(row['low'])==int(row['high'])==0
    run([],root/'empty')
    assert not list(read(root/'empty/summary.csv'))
    run([],root/'empty-with-calendar',membership=[coverage[-1][:4]+['0']])
    assert all(r['verified']=='0' and r['quota']=='' for r in read(root/'empty-with-calendar/summary.csv'))

    bad=root/'bad'
    first=build('exact',0,'2','1','2',7)
    for j,value in [(0,'not/slug'),(1,'20310229'),(1,'20311301'),(2,''),(3,'123'),(3,'12345a'),
                    (4,'0'),(4,'1'),(4,'-1'),(4,'inf'),(5,'-0.00'),(5,'nan'),(6,'0'),(6,''),
                    (7,'0'),(7,'-1'),(8,'2'),(9,'yes'),(10,'')]:
        mutated=list(first)
        mutated[j]=value
        run([mutated],bad,False)
    run([first,first],bad,False)
    run([first,first[:1]+[DATE[1],'Y']+first[3:]],bad,False)
    run([first],bad,False,[])
    run([first],bad,False,[first[:4]+['0']])
    run([first],bad,False,[first[:4]+['1']]*2)
    run([first[:-1]],bad,False)
    run([first+['x']],bad,False)
    assert not bad.exists()
    print('synthetic board checks',checks,'assignment',assignment,'determinism, missing and refusal controls passed')
