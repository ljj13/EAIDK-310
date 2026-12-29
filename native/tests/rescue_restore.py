import os
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryFile() as disk:
    initial = b'Z' * (16 << 20)
    def case(mode, *args, answer=b'RESTORE\n', good=False, payload=None, start=8 << 20):
        disk.seek(0)
        disk.write(initial)
        disk.flush()
        result = subprocess.run([*sys.argv[1:], str(disk.fileno()), mode, *args], input=answer,
                                pass_fds=(disk.fileno(),), capture_output=True, timeout=15)
        assert result.returncode == (0 if good else 1), result
        expected = bytearray(initial)
        if payload is not None:
            expected[start:start+len(payload)] = payload
        disk.seek(0)
        assert disk.read() == expected, args
        if mode == 'load' and not good:
            assert not result.stdout, result

    for bad in (b'', b'RESTORE', b'restore\n', b'RESTORE \n', b' RESTORE\n'):
        case('ok', 'uboot', answer=bad)
    for fault in ('short', 'read', 'corrupt', 'sync', 'ok'):
        case(fault, 'uboot', good=fault == 'ok', payload=b'X' * (511 if fault == 'short' else 4 << 20))
    case('ok', 'idbloader', good=True, payload=b'X' * 8290304, start=32768)
    f = Path(tmp) / 'image'
    with f.open('wb') as out:
        for size in (0, 4194303, 4194304, 4194305):
            out.truncate(size)
            case('load', f, '--window', 'uboot', '--yes')
    if 'EAIDK_P10_IMAGES' in os.environ:
        folder = Path(os.environ['EAIDK_P10_IMAGES'])
        for window, file, start in [('idbloader','idbloader-32K-8M.img',32768), ('uboot','uboot-8M-12M.img',8 << 20)]:
            src = folder / file
            case('load', src, '--window', window, '--yes', good=True, payload=src.read_bytes(), start=start)
            case('load', src, '--window', window)
            case('load', src, '--window', window, '--yes', '--yes')
            case('load', src, '--window', 'other', '--yes')
            case('load', src, '--yes')
        print('P10 pinned image round trips PASS')
    print('restore bounds, confirmation, faults PASS')
