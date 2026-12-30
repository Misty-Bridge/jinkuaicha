import datetime as dt, tempfile, subprocess, sys, csv
from pathlib import Path
with tempfile.TemporaryDirectory() as tmp:
    p=Path(tmp)
    pred=[];labels=[]
    for i in range(110):
        d=dt.date(2025,1,1)+dt.timedelta(days=i)
        if d.weekday()>4:continue
        release=(d-dt.timedelta(days=d.weekday()+1)).strftime('%Y%m%d')
        prev=(d-dt.timedelta(days=1)).strftime('%Y%m%d')
        s=d.strftime('%Y%m%d')
        for j in range(6):
            k=f'{s} 51000{j}'
            pred.append(f"{k} ETF {s}150000 {s}150000 {s}15000{j} {release}090000 v {prev} 1 1.000 1 0.99 1.01 1 2 NA NA NA NA 1.01")
            if j or i<105:labels.append(f"{k} {s}200000 {s}210000 1.00")
    def run():
        (p/'pred.txt').write_text('\n'.join(pred))
        (p/'labels.txt').write_text('\n'.join(labels))
        return subprocess.run([sys.argv[1],'synthetic'],cwd=p).returncode
    assert run()==0
    def read(f):
        return list(csv.DictReader((p/f).read_text().splitlines(),delimiter=' '))
    assert subprocess.run([sys.argv[1],'forward'],cwd=p).returncode!=0
    rows=read('selection.tsv')[-6:]
    assert len(rows)==6 and sum(int(x['base']) for x in rows)==4
    assert {r['code'] for r in rows if r['base']=='1'}=={'510000','510001','510002','510003'}
    assert any(x['error']=='-1' and x['base']=='1' for x in rows)
    pred[-1]=pred[-1].replace('150005','150501')
    assert run()==0 and read('audit.tsv')[-1]['eligible']=='0'
    labels.append(labels[0])
    assert run()!=0

    labels.pop()
    pred[-1]=pred[-1].replace('150501','150005')
    assert run()==0
    calibrated=read('audit.tsv')[-1]
    assert float(calibrated['q'])==0
    assert float(calibrated['lo'])==float(calibrated['hi'])==1
    pred=[r.replace(' v ',' '+'a'*64+' ') for r in pred]
    assert run()==0
    def forward():
        return subprocess.run([sys.argv[1],'forward'],cwd=p).returncode
    def receipts(t):
        (p/'receipts.txt').write_text('\n'.join(' '.join([d,c,'a'*64,release,d+'150010',d+t,'verified']) for d,c,_,_,_,_,release,*rest in map(str.split,pred)))
    receipts('150011')
    assert forward()==0
    receipts('150501')
    assert forward()!=0
    pred[-1]=pred[-1].replace('a'*64,'b'*64)
    assert run()!=0
