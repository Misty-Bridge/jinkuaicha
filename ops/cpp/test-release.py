"""Exercise the local C++ packaging checks on a throwaway copy of one known bundle."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parent
VERIFY = TOOLS / "check-release.sh"
MAKE = TOOLS / "make-release.sh"


def main(role, directory, pin):
    count = 0

    def run(tool, *args, expected=2, env=None):
        nonlocal count
        result = subprocess.run(["bash", tool, *args], timeout=30, env=env,
                                stdin=subprocess.DEVNULL, capture_output=True)
        if result.returncode != expected:
            raise AssertionError((tool.name, count + 1, expected, result.returncode))
        count += 1

    # Only copy a verified plain directory, never execute or edit its payload.
    run(VERIFY, role, directory, pin, expected=0)
    with tempfile.TemporaryDirectory(prefix="jkc-check-") as work:
        base = Path(work)
        draft = base / "draft"
        shutil.copytree(directory, draft)
        program = next(draft.glob("jkc_*"))
        manifest = draft / "SHA256SUMS"
        license_file = draft / "LICENSE"
        license_bytes = license_file.read_bytes()

        run(VERIFY, role, draft, pin, expected=0)
        run(VERIFY, "unknown", draft, pin)
        run(VERIFY, "identity" if role != "identity" else "market", draft, pin)
        run(VERIFY, role, draft, pin[:-1])
        run(VERIFY, role, draft, ("0" if pin[0] != "0" else "1") + pin[1:])
        link = base / "link"
        link.symlink_to(draft, target_is_directory=True)
        run(VERIFY, role, link, pin)
        extra = draft / ".extra"
        extra.write_bytes(b"test")
        run(VERIFY, role, draft, pin)
        extra.unlink()

        program.chmod(0o644)
        run(VERIFY, role, draft, pin)
        program.chmod(0o755)
        license_file.write_bytes(license_bytes + b"changed")
        run(VERIFY, role, draft, pin)
        other = base / "plain"
        other.write_bytes(license_bytes)
        license_file.unlink()
        run(VERIFY, role, draft, pin)
        license_file.symlink_to(other)
        run(VERIFY, role, draft, pin)
        license_file.unlink()
        license_file.write_bytes(license_bytes)
        original = manifest.read_bytes()
        altered = original + original.splitlines(keepends=True)[0]
        manifest.write_bytes(altered)
        run(VERIFY, role, draft, hashlib.sha256(altered).hexdigest())
        manifest.write_bytes(original)
        run(VERIFY, role, draft, pin, expected=0)

        # These must all stop before CMake runs.
        destination = base / "not-built"
        run(MAKE, "unknown", destination)
        run(MAKE, role, draft)
        run(MAKE, role, link)
        run(MAKE, role, TOOLS / "do-not-create-here")
        run(MAKE, role, destination, env={**os.environ, "JKC_NOTICE_ROOT": str(base)})
        if destination.exists():
            raise AssertionError("unexpected release")
        run(VERIFY, role, directory, pin, expected=0)
    print(role, count, "packaging checks passed")


if __name__ == "__main__":
    main(*sys.argv[1:])
