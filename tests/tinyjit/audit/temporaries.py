"""Differential checks for inlining scalar consumers of local objects and slices."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from random import Random
import subprocess

SEED = 607927
N = 65536

# Exactly one hot JS call site in each standalone proof. The loop crosses
# a branch before calling the leaf. Its argument and result remain live.
OBJECT = """
function width(x, y) {
    const range = {lower: x, upper: y};
    return range.upper - range.lower;
}
function accumulate(f, n) {
    let sum = 0;
    for (let i = 0; i < n; i++) {
        if (i & 8) sum -= 3;
        sum += f(i & 63, (i * 7) & 127);
    }
    return sum;
}
"""
SCAN = """
function scan(f, s, n) {
    let sum = 0;
    for (let i = 0; i < n; i++) {
        if (i & 4) sum += 2;
        sum += f(s, (i & 31) - 13);
    }
    return sum;
}
"""
SLICE = """
function measure(s, k) {
    const cut = s.slice(k, k + 5);
    return cut.length;
}""" + SCAN
TEXT = r'"0a\u4e0a\ud83d\udeb2z9\u0000!"'
PROOFS = {
    'object': OBJECT + f'print(accumulate(width, {N}));',
    'slice': SLICE + f'print(scan(measure, {TEXT}, {N}));',
}

# Only the innermost leaf looks up slice. Its dependency must survive
# flattening into both callers. Duplicate literal fields use the last value.
NESTED = SCAN + """
function part(s, x) {
    const pos = {at: x, at: x + 1};
    const alias = pos;
    return s.slice(alias.at).length;
}
function inner(s, x) { return part(s, x) + 1; }
function outer(s, x) { return inner(s, x) - 1; }
const text = 'abcFoobar1234';
""" + f'print(scan(outer, text, {N}));' + """
const original = Object.getOwnPropertyDescriptor(String.prototype, 'slice');
let lookups = 0, calls = 0;
try {
    Object.defineProperty(String.prototype, 'slice', {
        get() {
            lookups++;
            return function (i) { ++calls; return {length: i}; };
        }
    });
    print(scan(outer, text, 32), lookups, calls);
    if (lookups !== 32 || calls !== 32) throw Error('stale nested builtin');
} finally {
    Object.defineProperty(String.prototype, 'slice', original);
}
"""

# Mutations occur after OSR warmup on the same callback and bytecode.
# Preserve the getter/call/length read sequence, receiver, and thrown value.
REPLACE = SLICE + r"""
const original = Object.getOwnPropertyDescriptor(String.prototype, 'slice');
const text = 'Abc\u0000\ud800defghi';
const token = {};
const log = [];
function replacement(lo, hi) {
    'use strict';
    log.push(['call', typeof this, this, lo, hi]);
    return {get length() { log.push('length'); return hi - lo + 1; }};
}
print(scan(measure, text, 16384));
try {
    String.prototype.slice = replacement;
    print(scan(measure, text, 37));
    Object.defineProperty(String.prototype, 'slice', {
        configurable: true,
        get() { log.push('lookup'); return replacement; }
    });
    print(scan(measure, text, 33));
    Object.defineProperty(String.prototype, 'slice', original);
    print(scan(measure, text, 8192));
    let reads = 0;
    Object.defineProperty(String.prototype, 'slice', {
        configurable: true,
        get() {
            log.push(++reads);
            if (reads === 7) throw token;
            return original.value;
        }
    });
    try { scan(measure, text, 35); throw Error('expected getter error'); }
    catch (e) { if (e !== token || reads !== 7) throw e; }
    Object.defineProperty(String.prototype, 'slice', original);
    print(scan(measure, text, 8192));
    const key = {valueOf() {
        log.push('key');
        String.prototype.slice = replacement;
        return 2;
    }};
    print(measure(text, key));
    print(measure(text, 3));
    delete String.prototype.slice;
    try { scan(measure, text, 4); throw Error('expected TypeError'); }
    catch (e) { if (!(e instanceof TypeError)) throw e; log.push(e.name); }
} finally {
    Object.defineProperty(String.prototype, 'slice', original);
}
print(JSON.stringify(log));
print(scan(measure, text, 8192));
"""

SHAPE = r"""
function metric(v) {
    const tmp = {lhs: v.left, rhs: v.right};
    return tmp.lhs * tmp.rhs;
}
function fold(f, v, n) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += f(v);
    return sum;
}
const v = {left: 7, right: 3};
print(fold(metric, v, 16384));
delete v.left;
v.pad = 9;
v.left = -2;
print(fold(metric, v, 128));
const events = [];
let step = 0;
const marker = {};
Object.defineProperty(v, 'left', {
    configurable: true,
    get() {
        events.push(['read', ++step]);
        this.right += 1;
        if (step === 11) throw marker;
        return {valueOf() { events.push(['coerce', v.right]); return -2; }};
    }
});
try { fold(metric, v, 512); throw Error('missing exception'); }
catch (e) { if (e !== marker || step !== 11) throw e; }
print(v.right);
delete v.left;
Object.setPrototypeOf(v, {get left() { events.push('proto'); return 1.5; }});
const proxy = new Proxy(v, {
    get(o, k, receiver) {
        events.push(k);
        return Reflect.get(o, k, receiver);
    }
});
print(fold(metric, proxy, 13));
Object.defineProperty(v, 'left', {value: 42});
print(fold(metric, v, 4096));
print(JSON.stringify(events));
"""

OVERFLOW = """
function next(x) {
    const point = {before: x, after: x + 17};
    return point.after - point.before;
}
function walk(fn, start, state, n) {
    let sum = 0;
    for (let i = 0; i < n; i++) {
        state.visits++;
        sum += fn(start + i);
    }
    return sum;
}
const state = {visits: 0};
print(walk(next, 10, state, 32768));
for (const start of [2147483600, 2147483640, -2147483648, -1, 0.25]) {
    print(walk(next, start, state, 128), state.visits);
}
if (state.visits !== 32768 + 128 * 5) throw Error('store lost or replayed');
"""

ESCAPE = OBJECT + """
const saved = [];
function expose(x, y) {
    const obj = {n: x, extra: y};
    const alias = obj;
    saved.push({first: obj, second: alias});
    alias.n += 2;
    return obj.n;
}
function read(x, y) {
    const left = {n: x, m: y};
    const right = {pair: left, self: left};
    right.pair.m += 5;
    return right.self.m;
}
function outer(x, y) {
    const a = {lhs: x, rhs: y};
    return width(a.rhs, a.lhs);
}
print(accumulate(width, 8192));
print(accumulate(expose, 4096));
if (saved.length !== 4096 || new Set(saved.map(x => x.first)).size !== saved.length)
    throw Error('escaped identity');
for (let i = 0; i < saved.length; ++i) {
    const p = saved[i];
    if (p.first !== p.second || p.first.n !== (i & 63) + 2 ||
        p.second.extra !== ((i * 7) & 127)) throw Error('escaped value');
}
print(accumulate(read, 4096));
print(accumulate(outer, 4096));
print(accumulate(width, 4096));
"""


def random_case():
    gen = Random(SEED)
    edges = ['NaN', '-0', '0', 'Infinity', '-Infinity', 'Number.MIN_VALUE',
             'Number.MAX_VALUE', '-2147483648', '2147483647', '2**53']
    def operand():
        if gen.randrange(3) == 0:
            return gen.choice(edges)
        return str(gen.randint(-10**8, 10**8) / gen.choice([1, 4, 64]))
    samples = []
    for _ in range(512):
        s = ''.join(chr(gen.choice([0, 35, 65, 391, 23225, 0xD812, 0xDC14, 0x1F33D]))
                    for _ in range(gen.randrange(40)))
        samples.append(f'[{operand()},{operand()},{json.dumps(s)}]')
    return OBJECT + SLICE + """
function exact(x) { return Object.is(x, -0) ? '-0' : String(x); }
function apply(f, a, b) { return f(a, b); }
function lengthAt(f, s, x) { return f(s, x); }
for (let i = 0; i < 8192; ++i) {
    apply(width, 1, 2);
    lengthAt(measure, 'a\u4e2db', 1);
}
for (const [a, b, s] of [""" + ','.join(samples) + """]) {
    print(exact(apply(width, a, b)), exact(lengthAt(measure, s, a)),
          exact(lengthAt(measure, s, b)));
}
"""


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, required=True)
    parser.add_argument('--qjs', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--observe', action='store_true',
                        help='P19 comparison only. Require output equivalence, record native counts.')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    cases = dict(PROOFS, replace=REPLACE, shape=SHAPE, overflow=OVERFLOW,
                 escape=ESCAPE, random=random_case(), nested=NESTED)
    modes = {'stock': [args.stock], 'off': [args.qjs, '--jit=off', '--jit-stats'],
             'on': [args.qjs, '--jit=on', '--jit-stats'],
             'forced': [args.qjs, '--jit=on', '--jit-threshold=1', '--jit-stats']}
    report = dict(seed=SEED, observation=args.observe, stock=digest(args.stock),
                  qjs=digest(args.qjs), cases={}, complete=False)
    result = args.out/'results.json'
    result.write_text(json.dumps(report, indent=2))
    for name, source in cases.items():
        path = args.out/(name+'.js')
        path.write_text(source)
        case = report['cases'][name] = dict(input=digest(path))
        for mode, cmd in modes.items():
            proc = subprocess.run([*cmd, '--script', path], capture_output=True, timeout=60)
            (args.out/f'{name}.{mode}.out').write_bytes(proc.stdout)
            (args.out/f'{name}.{mode}.err').write_bytes(proc.stderr)
            if proc.returncode or not proc.stdout:
                raise RuntimeError(f'{name} {mode} exit={proc.returncode}: {proc.stderr[-600:]}')
            if mode == 'stock':
                ref = proc.stdout
                case.update(output=sha256(ref).hexdigest(), lines=len(ref.splitlines()))
                continue
            if proc.stdout != ref:
                raise ValueError(f'{name} {mode} differs from stock')
            prefix, sep, stats = proc.stderr.partition(b'JIT ')
            if prefix or not sep:
                raise RuntimeError(f'{name} {mode} diagnostics: {proc.stderr[:500]}')
            s = case[mode] = json.loads(stats)
            if (s['compile_failures'] or s['runtime_errors'] or
                    (mode == 'off' and (s['compiled'] or s['entries']))):
                raise ValueError(f'{name} {mode} compiler state: {s}')
            if args.observe or mode == 'off':
                continue
            if not s['inline_sites'] or not s['inlined_calls']:
                raise ValueError(f'{name} {mode} no inline execution: {s}')
            if name in PROOFS or name == 'nested':
                calls = N * (3 if name == 'nested' else 1)
                if not (calls * 0.90 < s['inlined_calls'] <= calls and
                        s['iterations'] > N * 0.90 and s['interrupts']):
                    raise ValueError(f'{name} {mode} no sustained inline path: {s}')
            guard = {'replace': 'method_misses', 'nested': 'method_misses',
                     'shape': 'shape_misses', 'overflow': 'overflows',
                     'escape': 'call_misses', 'random': 'guard_misses'}.get(name)
            if guard and not s[guard]:
                raise ValueError(f'{name} {mode} no {guard}: {s}')
        print(name, case['lines'], 'lines, default/forced inlined',
              case['on']['inlined_calls'], case['forced']['inlined_calls'])
        result.write_text(json.dumps(report, indent=2))
    report['complete'] = True
    result.write_text(json.dumps(report, indent=2)+'\n')


if __name__ == '__main__':
    main()
