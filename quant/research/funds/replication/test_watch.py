"""Offline integration of the actual C++ CLI. No public or production fetches."""
import datetime as dt,hashlib,json,pathlib,subprocess,tempfile,sys
exe=sys.argv[1]
with tempfile.TemporaryDirectory() as tmp:
    root=pathlib.Path(tmp)
    (root/'raw').mkdir()
    (root/'events').mkdir()
    code='510300'
    def record(seq,nav,previous='',roster='a'*64):
        day='2026-12-29'
        d=dt.datetime.fromisoformat(day+'T00:00:00+08:00')
        rows=[dict(x=int(d.timestamp()*1000),y=nav,equityReturn=0),
              dict(x=int(d.timestamp()*1000)+86400000,y=100,equityReturn=0)]
        s='/*2026-12-30 08:00:00*/var fS_code = "'+code+'";var Data_netWorthTrend = '+json.dumps(rows)+';'
        h=hashlib.sha256(s.encode()).hexdigest()
        (root/'raw'/(h+'.js')).write_bytes(s.encode())
        ts=f'2026-12-30T00:00:0{seq}Z'
        e=dict(seq=seq,previous_version=previous,version=h,input_hash=roster,code=code,validated_at=ts,
               received_at=ts,source_time='2026-12-30T08:00:00+08:00')
        (root/'events'/f'{seq:012d}.json').write_text(json.dumps(e))
        return h
    def at(i,bad=False):
        p=subprocess.run([exe,'--asof',tmp,'2026-12-30',f'2026-12-30T00:00:0{i}Z'],capture_output=True)
        if bad:
            assert p.returncode!=0 and not p.stdout
            return
        assert p.returncode==0
        return json.loads(p.stdout)
    v=record(1,1)
    w=record(2,2,v)
    assert at(1)=={}
    assert at(2)[code]['nav']==1
    assert at(3)[code]['nav']==2 and at(3)[code]['formal_eligible'] is False
    record(3,3,w,'b'*64)
    at(4,True)
    record(3,3,'')
    at(4,True)
    record(3,3,w)
    (root/'raw'/(v+'.js')).write_bytes(b'corrupt')
    at(4,True)
