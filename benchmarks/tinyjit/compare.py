"""Compare warm execution with TinyJIT off and on in fresh qjs processes."""
import argparse
import json
import math
from pathlib import Path
from statistics import median
import subprocess


KERNELS = Path(__file__).with_name('kernels.js')
CASES = ('integer', 'double', 'array', 'float64', 'call', 'object', 'string', 'method')


def measure(qjs, rounds):
    for case in CASES:
        reference = None
        for i in range(rounds):
            pair = {}
            for mode in (('off', 'on') if i % 2 == 0 else ('on', 'off')):
                output = subprocess.check_output(
                    [qjs, '--jit=' + mode, KERNELS, case], text=True, timeout=60)
                row = json.loads(output)
                if reference is None:
                    reference = row['result']
                if row['result'] != reference or not math.isfinite(reference):
                    raise ValueError(f'{case}/{mode}: result mismatch')
                if not math.isfinite(row['ms']) or row['ms'] <= 0:
                    raise ValueError(f'{case}/{mode}: invalid timing')
                pair[mode] = row['ms']
            yield dict(case=case, round=i + 1, result=reference, ms=pair)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qjs', type=Path)
    parser.add_argument('--rounds', type=int, default=6)
    parser.add_argument('--json', action='store_true', help='print all samples')
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error('--rounds must be positive')
    rows = list(measure(args.qjs.resolve(), args.rounds))
    if args.json:
        print(json.dumps(rows, indent=2))
        return
    print(f"{'case':10} {'off (ms)':>12} {'on (ms)':>12} {'off/on':>10}")
    for case in CASES:
        times = [r['ms'] for r in rows if r['case'] == case]
        off, on = (median(t[m] for t in times) for m in ('off', 'on'))
        print(f'{case:10} {off:12.3f} {on:12.3f} {off / on:9.2f}x')


if __name__ == '__main__':
    main()
