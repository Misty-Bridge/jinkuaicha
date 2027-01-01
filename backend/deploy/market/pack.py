"""Build a five-item market-only rehearsal package. Never starts a service."""
import sys,hashlib,re,os
from pathlib import Path
def check(ok):
    if not ok: raise SystemExit("market package rejected")
def sha(b):return hashlib.sha256(b).hexdigest()
def items(root,worker,digest):
    check(worker.is_file() and not worker.is_symlink() and re.fullmatch('[0-9a-f]{64}',digest))
    elf=worker.read_bytes()
    check(sha(elf)==digest and elf[:6]==b'\x7fELF\x02\x01' and elf[18:20]==b'\x3e\x00')
    w=(root/'ingest/worker-market-grants.sql').read_text()
    check([l for l in w.splitlines() if l.startswith('\\')]==[r'\set market_only 1',r'\ir worker-grants.sql'])
    s=(root/'ingest/worker-grants.sql').read_text()
    check([l for l in s.splitlines() if l.startswith('\\')]==[r'\if :{?market_only}',r'\else',r'\endif'])
    before,rest=s.split('\\if :{?market_only}\n')
    safe,rest=rest.split('\\else\n')
    unsafe,after=rest.split('\\endif\n')
    check(unsafe.strip()=='GRANT SELECT,INSERT ON jkc_archive_revision TO :"worker";')
    grant=before+safe+after
    check('GRANT SELECT ON jkc_archive_revision TO :"worker";' in grant and 'GRANT SELECT,INSERT ON jkc_archive_revision' not in grant)
    return {'jkc_worker':elf,'sql/ingest-schema.sql':(root/'ingest/schema.sql').read_bytes(),
        'sql/worker.sql':(root/'ingest/worker.sql').read_bytes(),
        'sql/archive-schema.sql':(root/'storage/archive.sql').read_bytes(),
        'sql/worker-market-grants.sql':grant.encode()}
def manifest(files):
    return ''.join(sha(b)+'  '+p+'\n' for p,b in sorted(files.items())).encode()
def verify(path,files,pin):
    check(not path.is_symlink() and path.is_dir())
    check({f.relative_to(path).as_posix() for f in path.rglob('*')}==set(files)|{'sql','SHA256SUMS'})
    for f in path.rglob('*'):check(not f.is_symlink() and (f.is_dir() or f.is_file() and f.stat().st_nlink==1))
    check(manifest(files)==(path/'SHA256SUMS').read_bytes() and sha(manifest(files))==pin)
    for name,b in files.items():check((path/name).read_bytes()==b)
if __name__=='__main__':
    os.umask(0o077)
    op,root,worker,digest,out,*pin=sys.argv[1:]
    files=items(Path(root),Path(worker),digest)
    out=Path(out)
    if op=='pack' and not pin:
        out.mkdir()
        (out/'sql').mkdir()
        for name,b in files.items():(out/name).write_bytes(b)
        (out/'jkc_worker').chmod(0o500)
        (out/'SHA256SUMS').write_bytes(manifest(files))
        pin=[sha(manifest(files))]
    else:check(op=='verify' and len(pin)==1)
    verify(out,files,pin[0])
    print(pin[0])
