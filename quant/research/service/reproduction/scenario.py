"""Run the deterministic synthetic clock without persisting any receipts."""
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="paper-week-") as folder:
    if sys.argv[2:] not in ([], ["year"]):
        raise SystemExit("unexpected argument")
    args = [] if sys.argv[2:] == ["year"] else ["paper"]
    subprocess.run([Path(sys.argv[1]).absolute(), *args, folder],
                   check=True, timeout=180)
