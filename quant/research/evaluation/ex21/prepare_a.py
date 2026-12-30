"Support functions for the offline verification example."
from datetime import date
import hashlib

def require(ok,msg):
    if not ok:raise ValueError(msg)

def sha(path):
    h=hashlib.sha256()
    with path.open("rb") as inp:
        for buf in iter(lambda:inp.read(1048576),b""):h.update(buf)
    return h.hexdigest()

def iso(s):
    d=date.fromisoformat(s)
    require(d.isoformat()==s,"ISO dates required")
    return d
