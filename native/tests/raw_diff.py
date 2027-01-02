"""Use the existing Python reader and transitions on in-memory pairs."""
from pathlib import Path
import random
import runpy
import subprocess
import sys

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota/eaidk-bootstate'))
encode, select = legacy['raw_encode'], legacy['raw_select']


class Model(legacy['RawBootState']):
    def __init__(self, pair):
        self.pair = list(pair)
        self.writable = True
        self.lba_a, self.lba_b = 0, 1
        self.size = 0  # suppress optional diagnostic sector
        self.steps = []

    def _sector(self, lba):
        return self.pair[lba]

    def _store(self, state, upgrade, label=b''):
        target = 1 - state['selected']
        self.pair[target] = encode(state['sequence'] + 1, 0, upgrade, 0, label)
        self.steps.append((target, self.pair[target]))
        return self.read_state()


def expected(pair):
    state = select(pair)
    yield bytes([state['selected'] + 1, *(r['usable'] for r in state['parsed'])])
    for action in ('arm', 'clear'):
        model = Model(pair)
        try:
            getattr(model, action)()
        except legacy['RawFormatError']:
            if model.steps:
                raise
            yield bytes(514)
        else:
            index, record = model.steps[0]
            yield bytes([index + 1, len(model.steps)]) + record


def cases():
    rng = random.Random(310)
    for n in range(4096):
        a = rng.choice([rng.getrandbits(32), 0, 77, 2**32-1-rng.randrange(7)])
        b = (a + rng.choice([1, -1, 0, 2**31, rng.getrandbits(32)])) % 2**32
        pair = []
        for seq in (a, b):
            count, upgrade = rng.choice([(0, 0), (0, 0), (0, 1), (1, 1), (2, 1), (1, 0), (0, 2)])
            raw = bytearray(encode(seq, count, upgrade, rng.randrange(256), rng.randbytes(16)))
            if rng.randrange(5) == 0:
                raw[rng.randrange(512)] ^= 1 << rng.randrange(8)
            pair.append(bytes(raw))
        if n % 17 == 0:
            pair[1] = pair[0]
        yield pair


if __name__ == '__main__':
    pairs = list(cases())
    result = subprocess.run(sys.argv[1:], input=b''.join(map(b''.join, pairs)),
                            stdout=subprocess.PIPE, check=True, timeout=25)
    if len(result.stdout) != 1031 * len(pairs):
        raise SystemExit('unexpected result size')
    for i, pair in enumerate(pairs):
        if result.stdout[i*1031:(i+1)*1031] != b''.join(expected(pair)):
            raise SystemExit(f'pair {i} diverged')
    print(f'{len(pairs)} selection, first-write and write-count comparisons passed')
