"""External, independently pinned replay policy. No self-approval or network."""
from functools import lru_cache
from hashlib import sha256
import json
import os
from pathlib import Path
import re


def unique(items):
    result = dict(items)
    if len(result) != len(items):
        raise ValueError("duplicate field in study record")
    return result


@lru_cache(maxsize=1)
def record():
    if not os.environ.get("INDEX_REPLAY_LOCK") or not os.environ.get("INDEX_REPLAY_SHA256"):
        raise ValueError("set INDEX_REPLAY_LOCK and INDEX_REPLAY_SHA256 to a reviewed local record")
    path = Path(os.environ["INDEX_REPLAY_LOCK"])
    pin = os.environ["INDEX_REPLAY_SHA256"]
    if not re.fullmatch("[0-9a-f]{64}", pin) or path.is_symlink() or not path.is_file():
        raise ValueError("invalid replay configuration")
    with path.open("rb") as f:
        raw = f.read(65537)
    if len(raw)>65536 or sha256(raw).hexdigest()!=pin:
        raise ValueError("study record changed")
    doc = json.loads(raw, object_pairs_hook=unique)
    if doc["schema"] != "index.replay.lock.v1" or not isinstance(doc["sha256"],dict):
        raise ValueError("invalid study record")
    return doc


def study_pin(k):
    pin = record()["sha256"][k]
    if not re.fullmatch("[0-9a-f]{64}",pin):
        raise ValueError("invalid study digest")
    return pin


def control(k):
    x = record()["control"][k]
    if not isinstance(x,str) or not re.fullmatch(r"[0-9]{1,4}\.[0-9]{1,8}", x):
        raise ValueError("invalid independent control")
    return x
