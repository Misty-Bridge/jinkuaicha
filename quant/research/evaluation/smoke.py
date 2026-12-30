"""Run a deterministic fixture in a fresh directory for each CTest invocation."""
from pathlib import Path
import subprocess
import sys
import tempfile

if __name__ == "__main__":
    runner=Path(__file__).resolve().parent / "selective" / "test_gate.py"
    with tempfile.TemporaryDirectory() as stage:
        subprocess.run([sys.executable, "-B", runner, stage, Path(sys.argv[1]).resolve()],check=True)
