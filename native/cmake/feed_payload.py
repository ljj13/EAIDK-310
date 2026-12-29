"""Bind the installer to exactly this build's independent feeder and service."""
from pathlib import Path
import sys

binary, service, header = map(Path, sys.argv[1:])
with header.open('w', encoding='ascii') as output:
    for name, source in [('feeder', binary), ('unit', service)]:
        data = source.read_bytes()
        if not 0 < len(data) <= 4*1024*1024:
            raise ValueError(source)
        output.write(f'static constexpr unsigned char {name}[] = {{\n')
        for i in range(0, len(data), 32):
            output.write(','.join(map(str, data[i:i+32]))+',\n')
        output.write('};\n')
