"""Verify stripped ARM64 files, DWARF pairs and the OTA feeder contract."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zlib


def check(objcopy, readelf, binary):
    debug = binary.with_suffix('.debug')

    elf = subprocess.check_output([readelf, '-Whld', '--dyn-syms', binary], text=True, timeout=10)
    for pattern in (r'Type:\s+DYN\b', r'FLAGS_1.*\bPIE\b', r'GNU_STACK .*\sRW\s',
                    r'GNU_RELRO\b', r'\bBIND_NOW\b', r'\bUND __stack_chk_fail\b'):
        if not re.search(pattern, elf):
            raise ValueError(f'missing ELF protection {pattern} for {binary}')

    text = subprocess.check_output([readelf, '-WSn', binary], text=True, timeout=10)
    ident, = re.findall(r'Build ID: ([0-9a-f]{40})\b', text)
    prod = set(re.findall(r'\[\s*\d+\]\s+(\.[^ ]+)', text))
    # The separate debug ELF intentionally lacks PT_INTERP contents. Inspect
    # its sections, not its program headers, with the matching GNU objdump.
    objdump = readelf.removesuffix('readelf') + 'objdump'
    table = subprocess.check_output([objdump, '-ht', debug], text=True, timeout=10)
    symbols = set(re.findall(r'^\s*\d+\s+(\.\S+)\s+', table, re.M))
    if not {'.debug_info', '.debug_line'} <= symbols or not re.search(r'\smain$', table, re.M):
        raise ValueError(f'missing or mismatched symbols for {binary}')
    if '.symtab' in prod or any(name.startswith('.debug') for name in prod):
        raise ValueError(f'unstripped {binary}')
    with tempfile.TemporaryDirectory() as tmp:
        note = Path(tmp)/'note'
        subprocess.run([objcopy, '--dump-section', f'.note.gnu.build-id={note}', debug,
                        Path(tmp)/'debug-copy'], check=True, timeout=10)
        if note.read_bytes() != bytes.fromhex('040000001400000003000000474e5500' + ident):
            raise ValueError(f'mismatched debug ID for {binary}')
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
    objcopy, readelf, profile, main, feed, versions = sys.argv[1:]
    for path in [main, feed, versions]:
        check(objcopy, readelf, Path(path))
    if Path(main).read_bytes().count(Path(feed).read_bytes()) != int(profile != 'Rescue'):
        raise ValueError('unexpected embedded feeder count')
