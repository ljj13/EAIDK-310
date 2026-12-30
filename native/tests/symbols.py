"""Verify stripped ARM64 files, DWARF pairs and the OTA feeder contract."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zlib


def check(objcopy, readelf, binary):
    debug = binary.with_suffix('.debug')

    def sections(file):
        text = subprocess.check_output([readelf, '-WSn', file], text=True, timeout=10)
        ident, = re.findall(r'Build ID: ([0-9a-f]{40})\b', text)
        return ident, set(re.findall(r'\[\s*\d+\]\s+(\.[^ ]+)', text))

    ident, prod = sections(binary)
    other, symbols = sections(debug)
    if ident != other or not {'.debug_info', '.debug_line', '.symtab'} <= symbols:
        raise ValueError(f'missing or mismatched symbols for {binary}')
    if '.symtab' in prod or any(name.startswith('.debug') for name in prod):
        raise ValueError(f'unstripped {binary}')
    with tempfile.TemporaryDirectory() as tmp:
        link = Path(tmp)/'link'
        # Explicit output: never rewrite the input ELF when dumping sections.
        subprocess.run([objcopy, '--dump-section', f'.gnu_debuglink={link}', binary,
                        Path(tmp)/'copy'], check=True, timeout=10)
        name = debug.name.encode() + b'\0'
        expected = name + bytes(-len(name) % 4) + zlib.crc32(debug.read_bytes()).to_bytes(4, 'little')
        if link.read_bytes() != expected:
            raise ValueError(f'invalid debug link for {binary}')
    print(binary.name, ident, binary.stat().st_size, debug.stat().st_size)


if __name__ == '__main__':
    objcopy, readelf, profile, main, feed = sys.argv[1:]
    for path in [main, feed]:
        check(objcopy, readelf, Path(path))
    if Path(main).read_bytes().count(Path(feed).read_bytes()) != int(profile != 'Rescue'):
        raise ValueError('unexpected embedded feeder count')
