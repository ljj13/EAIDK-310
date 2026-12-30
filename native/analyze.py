"""Analyze every native production translation unit from the host build."""
import concurrent.futures
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent
db = Path(sys.argv[1]).resolve()
jobs = min(8, max(1, int(os.getenv('JOBS', '4'))))
units = {}
for row in json.loads((db / 'compile_commands.json').read_text()):
    path = Path(row['file'])
    if path.is_relative_to(root) and not path.is_relative_to(root / 'tests'):
        if '-test.dir/' not in row['output']:
            units[path] = row
source = {p for p in root.rglob('*') if p.suffix in ('.c', '.cpp') and not p.is_relative_to(root / 'tests')}
if not source or source != units.keys():
    sys.exit(f'Production compilation database mismatch: {source ^ units.keys()}')


def tidy(path):
    # LLVM 18 uses c2x for C23 and cannot parse GCC 16's __builtin_popcountg.
    # Only the analysis frontend uses Ubuntu's system libstdc++ headers.
    args = ['clang-tidy', '-quiet', '-p', str(directory), '--extra-arg=--gcc-toolchain=/usr',
            '--warnings-as-errors=*', '--header-filter=.*/native/include/.*',
            '--checks=-*,clang-analyzer-core.*,clang-analyzer-unix.*,clang-analyzer-cplusplus.*,'
            'bugprone-use-after-move,bugprone-dangling-handle,bugprone-suspicious-memset-usage']
    if path.suffix == '.c':
        args.append('--extra-arg=-std=c2x')
    return subprocess.run([*args, path], capture_output=True, text=True, timeout=240)


with tempfile.TemporaryDirectory(dir=db) as work:
    directory = Path(work)
    project = directory / 'compile_commands.json'
    project.write_text(json.dumps(list(units.values())))
    print(f'Analyzing {len(units)} production units', flush=True)
    check = subprocess.run(['cppcheck', '--quiet', '--enable=warning,performance,portability',
                            '--error-exitcode=1', '--template={file}:{line}: {id}: {message}',
                            f'--project={project}', f'-j{jobs}'], timeout=600)
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        failures = [r for r in pool.map(tidy, units) if r.returncode]
    for result in failures:
        print(result.stdout, result.stderr, file=sys.stderr)
    print(f'cppcheck exit={check.returncode}; clang-tidy failures={len(failures)}/{len(units)}')
    sys.exit(int(bool(check.returncode or failures)))
