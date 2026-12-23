"""Differential regressions for detached numeric captures and guard recovery."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[3]
SEED = 917531
N = 65536
LOOP = """
function sum(fn, n) {
    let total = 0.5;
    for (let i = 0; i < n; ++i) total += fn(i);
    return total;
}
"""
# Exactly one call site inside the counted loop, with no other hot JS calls.
PROOF = LOOP + f"""
function make(k) {{ return function scale(x) {{ return x * k; }}; }}
print(sum(make(1.25), {N}));
"""
COMMON = """
function show(x) {
    if (Object.is(x, -0)) return "-0";
    return String(x);
}
"""
SWAP = LOOP + COMMON + """
function pair(k, live) {
    function scale(x) { return k * x; }
    function assign(x) { k = x; }
    if (live) {
        print(show(sum(scale, 128)));
        assign(-4);
        print(show(sum(scale, 128)));
        arguments[0] = 0.25; // sloppy mapped argument aliases the active cell
        print(show(sum(scale, 128)));
    }
    return [scale, assign];
}
const [mul, set] = pair(1.5, false);
const [other, change] = pair(-3, false);
print(sum(mul, 8192));
for (let i = 0; i < 64; i++) {
    print(sum(i & 1 ? mul : other, 95));
    set(i / 8);
    change(-i);
}
let side = 0;
set({valueOf() { ++side; set(2); return 0.5; }});
print(sum(mul, 128), side);
if (side !== 1) throw Error("conversion lost or repeated");
const marker = {};
for (let i = 0; i < 12; i++) {
    set(0.5);
    sum(mul, 256);
    set({[Symbol.toPrimitive]() { ++side; set(7); throw marker; }});
    try { sum(mul, 256); throw Error("missing exception"); }
    catch (e) { if (e !== marker) throw e; }
    print(sum(mul, 128), side);
}
if (side !== 13) throw Error("incorrect exception count");
for (const value of [null, undefined, true, "2.25", Symbol(), 1n, 0.25]) {
    set(value);
    try { print(show(sum(mul, 512))); }
    catch (err) { print(err.name); }
}
const [again, update] = pair(1.5, true);
print(sum(again, 128));
update(-0.125);
print(sum(again, 128));
"""
ALIASES = COMMON + """
function bind(k) {
    return [x => k * x, x => k + x, x => { k = x; }];
}
function step(a, b, x) { return a(x) - b(x); }
const [f, g, set] = bind(0.75);
const [h, j, change] = bind(-1.5);
for (let i = 0; i < 2048; i++) {
    if (i % 17 === 0) set(i / 4);
    if (i % 31 === 0) change(-i / 8);
    print(show(step(f, g, i)), show(step(h, j, i)), show(step(f, j, i)));
}
// The left conversion changes a shared binding before the second read.
let calls = 0;
set({valueOf() { ++calls; set(12); return 3; }});
print(step(f, g, 2), calls);
if (calls !== 1) throw Error("alias conversion count");
"""
ACTIVE = LOOP + """
function create(open) {
    function read(x) { return x + factor; }
    if (open) {
        let threw = false;
        try { sum(read, 256); }
        catch (e) { if (!(e instanceof ReferenceError)) throw e; threw = true; }
        if (!threw) throw Error("TDZ");
    }
    let factor = 0.5;
    if (open) {
        print(sum(read, 256));
        factor = 2;
        print(sum(read, 256));
    }
    return read;
}
print(sum(create(false), 8192));
print(sum(create(true), 8192));
"""
SPECIAL = COMMON + """
function make(k) { return [x => x * k, v => { k = v; }]; }
function apply(f, x) { return f(x); }
let [f, set] = make(1.5);
for (let i = 0; i < 4096; ++i) apply(f, i + 0.5);
for (let v of [NaN, -0, 0, -Infinity, Infinity, Number.MIN_VALUE, Number.MAX_VALUE,
               -2147483648, 2147483647, 2 ** 53, 1.25]) {
    set(v);
    for (let x of [1, -1, 0, -0, Infinity, -Infinity, NaN, 0.125])
        print(show(apply(f, x)));
}
"""


def randomized():
    gen = random.Random(SEED)
    def number():
        v = gen.randint(-32768, 32768)
        return v if gen.randrange(2) else v / 128
    triples = [[number(), number(), number()] for _ in range(512)]
    return COMMON + """
function create(a, b) {
    return [x => x * a + b, (u, v) => { a = u; b = v; }];
}
function use(f, x) { return f(x); }
const cells = [create(1, 2), create(3, 4), create(-0.5, 0.125)];
for (let i = 0; i < 2048; ++i) use(cells[0][0], i);
let index = 0;
for (const [a, b, x] of """ + json.dumps(triples) + """) {
    cells[index++ % 3][1](a, b);
    for (const [f] of cells) print(show(use(f, x)));
}
"""

# A native interrupt cannot be injected with qjs CLI flags. Compile this small
# host in the evidence directory against each matching static library.
HOST = r'''
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

static int stop(JSContext *ctx, void *arg) {
    int *polls = arg;
    return ++*polls == 3;
}
static JSValue eval(JSContext *ctx, const char *src) {
    return JS_Eval(ctx, src, strlen(src), "capture-host.js", JS_EVAL_TYPE_GLOBAL);
}
int main(int argc, char **argv) {
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) return 1;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) { JS_FreeRuntime(rt); return 1; }
    int polls = 0;
#ifndef STOCK
    JSJITStats before, after;
    JSJITMode mode = !strcmp(argv[1], "on") ? JS_JIT_ON :
                     !strcmp(argv[1], "profile") ? JS_JIT_PROFILE : JS_JIT_OFF;
    JS_SetJITMode(rt, mode);
    JS_SetJITThreshold(rt, 2);
#endif
    JSValue v = eval(ctx,
        "function make(k){return [x=>k*x,x=>{k=x}];}"
        "function run(f,n){let s=0.5;for(let i=0;i<n;i++)s+=f(i);return s;}"
        "const [f,set]=make(1.25);run(f,65536);");
    int ok = JS_IsNumber(v);
    JS_FreeValue(ctx, v);
#ifndef STOCK
    JS_GetJITStats(rt, &before);
#endif
    JS_SetInterruptHandler(rt, stop, &polls);
    v = eval(ctx, "run(f,1000000)");
    JS_SetInterruptHandler(rt, NULL, NULL);
    ok = ok && polls == 3 && JS_IsException(v) && JS_HasException(ctx);
    JS_FreeValue(ctx, v);
    JSValue exc = JS_GetException(ctx);
    ok = ok && JS_IsUncatchableError(exc);
    JS_FreeValue(ctx, exc);
#ifndef STOCK
    JS_GetJITStats(rt, &after);
    unsigned long long calls = after.inlined_calls - before.inlined_calls;
    unsigned long long exits = after.interrupts - before.interrupts;
    printf("%llu %llu\n", calls, exits);
    ok = ok && (mode == JS_JIT_ON ? calls > 0 && exits > 0 : !calls && !exits);
#endif
    v = eval(ctx, "set(-0.5); run(f,1024) === -261887.5");
    ok = ok && JS_IsBool(v) && JS_ToBool(ctx,v) && !JS_HasException(ctx);
    JS_FreeValue(ctx,v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok ? 0 : 1;
}
'''


def checked(cmd, source=None):
    result = subprocess.run(cmd, input=source, text=True, capture_output=True, timeout=60)
    if result.returncode:
        raise RuntimeError(f"{cmd} exited {result.returncode}\n{result.stdout[-500:]}\n{result.stderr[-2000:]}")
    return result


def interrupt(stock, qjs, out):
    path = out / 'interrupt.c'
    path.write_text(HOST)
    records = {}
    for binary, modes in [(stock, ['stock']), (qjs, ['off', 'profile', 'on'])]:
        build = binary.parent
        exe = out / ('interrupt-' + modes[0])
        flags = ['-DSTOCK'] if modes[0] == 'stock' else []
        link = build / 'CMakeFiles/qjs_exe.dir/link.txt'
        if link.exists():
            flags += [f for f in shlex.split(link.read_text()) if f.startswith('-fsanitize=')]
        checked(['cc', '-O2', '-I', ROOT / 'include', *flags, path, build / 'libqjs.a',
                 '-lm', '-ldl', '-o', exe])
        for mode in modes:
            output = checked([exe, mode]).stdout.split()
            rec = records[mode] = dict(polls=3, interrupted=True, recovered=True)
            if mode != 'stock':
                rec['inlined_calls'], rec['interrupts'] = map(int, output)
    return records

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, required=True, help='upstream QuickJS-NG qjs executable')
    parser.add_argument('--qjs', type=Path, default=Path('build/tinyjit/qjs'))
    parser.add_argument('--out', type=Path, default=Path('build/audit/captures'))
    args = parser.parse_args()
    stock, qjs, out = args.stock.resolve(), args.qjs.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    report = dict(seed=SEED, threshold=2, cases={}, binaries={
        str(f): hashlib.sha256(f.read_bytes()).hexdigest() for f in [stock, qjs]})
    cases = dict(proof=PROOF, swap=SWAP, aliases=ALIASES, active=ACTIVE,
                 special=SPECIAL, randomized=randomized())
    for case, source in cases.items():
        js = out / (case + '.js')
        js.write_text(source)
        ref = checked([stock, '--script', js]).stdout
        if not ref or (case == 'proof' and float(ref) != 0.5 + 1.25 * N * (N-1) / 2):
            raise AssertionError(f'{case} invalid oracle')
        row = report['cases'][case] = dict(lines=len(ref.splitlines()),
            sha256=hashlib.sha256(ref.encode()).hexdigest())
        for mode in ['off', 'profile', 'on']:
            proc = checked([qjs, '--jit=' + mode, '--jit-threshold=2', '--jit-stats', '--script', js])
            if proc.stdout != ref:
                (out / (case + '.expected')).write_text(ref)
                (out / (case + '.' + mode)).write_text(proc.stdout)
                raise AssertionError(f'{case} {mode} differs from stock')
            stats, = [json.loads(line[4:]) for line in proc.stderr.splitlines() if line.startswith('JIT ')]
            row[mode] = stats
            if stats['compile_failures'] or stats['runtime_errors'] or (mode != 'on' and stats['entries']):
                raise AssertionError(f'{case} {mode} unexpected native state')
        print(case, row['lines'], 'lines matched, inlined', row['on']['inlined_calls'])
    proof = report['cases']['proof']['on']
    if not (proof['inline_sites'] and 0.95*N < proof['inlined_calls'] <= N
            and proof['iterations'] > 0.95*N and proof['interrupts']):
        raise AssertionError(f'no sustained inline path for detached numeric closure: {proof}')
    report['interrupt'] = interrupt(stock, qjs, out)
    (out / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    print('interrupt and recovery matched', report['interrupt']['on'])


if __name__ == '__main__':
    main()
