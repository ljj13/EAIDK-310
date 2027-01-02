"""Real CLI must deny pipes and pseudoterminals, even under uid 0."""
import os
from pathlib import Path
import pty
import subprocess
import sys
import tempfile

emulator = sys.argv[1:-2]
subprocess.run([*emulator, sys.argv[-1]], check=True, timeout=30)
with tempfile.TemporaryDirectory() as tmp:
    run = Path(tmp)/'run'
    legacy = [sys.executable, '-B', Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-ota']
    native = [*emulator, sys.argv[-2], 'ota']
    pair = pty.openpty()
    try:
        for binary in (legacy, native):
            base = [*binary, '--run-dir', run, 'authorize-local']
            full = ['--candidate', '6.18.71-eaidk310-wifi3', '--stable', 'stable', '--bundle-sha256', 'a'*64]
            for args, code in (([], 3), (full, 3), (full[:2], 1), (full[:4], 1)):
                for fd in (subprocess.PIPE, pair[1]):
                    p = subprocess.run(base+args, stdin=fd, capture_output=True, timeout=10)
                    assert p.returncode == code and not (run/'local-authorization').exists(), (base, p)
    finally:
        for fd in pair:
            os.close(fd)
