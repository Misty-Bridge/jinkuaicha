"""Reusable CSV helpers only. No embedded roster or study hashes."""
from pathlib import Path
import csv
import hashlib


def digest(p):
    with Path(p).open('rb') as f:
        h = hashlib.sha256()
        for block in iter(lambda: f.read(1<<20), b''):
            h.update(block)
        return h.hexdigest()


def save(path, cols, items):
    with Path(path).open('x', newline='', encoding='utf8') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(cols)
        w.writerows(items)


def read(path):
    with Path(path).open('r', newline='', encoding='utf-8-sig') as f:
        yield from csv.DictReader(f)
