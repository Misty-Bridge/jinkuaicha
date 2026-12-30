"""Read a relative checksums file in the current research input directory."""
from prepare import digest


def verify(path):
    records = path.read_text(encoding='utf8').splitlines()
    if not records:
        raise ValueError('empty seal')
    for x in records:
        h, name = x.split('  ',1)
        if digest(name)!=h:
            raise ValueError(name)
