import re
import subprocess
import tempfile
import time
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    cmd = ['./lulinux', str(Path(tmp) / 'bench.img')]

    def run(script):
        result = subprocess.run(cmd, input=script, text=True, capture_output=True,
                                timeout=10, check=True)
        if result.stderr:
            raise RuntimeError(result.stderr)
        return result.stdout

    output = run('nice -1 busy 0 &\nnice 0 busy 0 &\nnice 1 busy 0 &\nsleep 2000\nps\nexit')
    ticks = list(map(int, re.findall(r' (\d+) busy$', output, re.M)))
    print('Preemptions by priority (-1, 0, 1):', ticks)
    print('Observed shares:', [round(100*x/sum(ticks), 1) for x in ticks])
    print('Target shares:  ', [round(100*x/19, 1) for x in (9, 6, 4)])
    for size in (8192, 131072):
        loops = 50
        start = time.monotonic()
        out = run(f'gen {size} > f\nbytes f\n' * loops + 'sync\n')
        elapsed = time.monotonic() - start
        assert out.splitlines() == [str(size)] * loops
        print(f'{loops} write/read pairs ({size} B), including startup and sync: {elapsed:.4f} s')
