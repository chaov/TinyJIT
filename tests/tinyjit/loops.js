// run.py starts a fresh VM per case so another loop cannot satisfy its counters.
function sum(n, x) {
    var s = x;
    for (var i = 0; i < n; i++) s += i;
    return s;
}

function letAdd(n, x) {
    let s = x;
    for (let i = 0; i < n; i++) s += i;
    return s;
}

function letSub(n, x) {
    let s = x;
    for (let i = 0; i < n; i++) s -= i;
    return s;
}

function countdown(n, x) {
    var i = n, s = x;
    while (i > 0) {
        s -= i;
        i--;
    }
    return s;
}

function doWhile(n, x) {
    var i = 0, s = x;
    do { s += i; i++; } while (i < n);
    return s;
}

function pair(n, x) {
    var i = 0, s = x;
    while (i < n) { s += i; i++; }
    while (i > 0) { s -= i & 7; i--; }
    return s;
}

function deadPhi(n) {
    var i = 0, t = 0, k = 0;
    while (i < n) {
        if (i & 1) { t = 1; k = i ^ 255; }
        else { t = 2; k = 3; }
        // The dead phi for t must not clobber the live phi for k.
        t = 0;
        i++;
    }
    return [i, t, k];
}

function merge(n, x) {
    var i = 0, t = 7, s = x;
    while (i < n) {
        if ((i & 3) < 2) t = i + 7;
        else t = i - 13;
        s += t;
        i++;
    }
    return s;
}

function stackPhi(n, x) {
    var s = x;
    for (var i = 0; i < n; i++)
        s = s - ((i & 1) === 0 ? (i | 5) : (i ^ 7));
    return s;
}

function bits(n, x) {
    var s = x;
    for (var i = 0; i < n; i++)
        s = ((s << i) ^ (~i >> (i & 31))) | 1;
    return s;
}

function unsigned(n, x) {
    var s = 0;
    for (var i = 0; i < n; i++) s = x >>> (i - 16);
    return s;
}

function swap(n, x) {
    var a = x, b = 3, tmp = 0, i = 0;
    while (i < n) {
        tmp = a;
        a = b;
        b = tmp;
        i++;
    }
    return [a, b, tmp, i];
}

function permuted(order) {
    const slots = ["i=-2", "s=x", "carry=3", "mask=31", "bias=9", "step=1", "cut=2"];
    const decl = order.split("").map(k => slots[k]).join(",");
    return Function("n", "x", `
        var ${decl};
        while (i < n) {
            if ((i & 3) < cut) s += (i ^ carry) & mask;
            else s -= bias | step;
            carry = s & mask;
            i += step;
        }
        return s;
    `);
}

function deep(n, x) {
    var count = 0, i = 0, s = x;
    while (i < n) {
        count += i;
        // On overflow in the inner add, the live operand stack includes 3.
        s = 3 + (s + i);
        i++;
    }
    return [count, s, i];
}

function inc(n, x) {
    var i = 0, s = x;
    while (i < n) { s++; i++; }
    return s;
}

function dec(n, x) {
    var i = 0, s = x;
    while (i < n) { s--; i++; }
    return s;
}

function access(n, x) {
    var a = [1, 2, 3, 4], s = x;
    for (var i = 0; i < n; i++) s += a[i & 3];
    return s;
}

function floatMath(n, x) {
    // Exact binary fractions also keep the repeated benchmark checksum exact.
    var s = x + 0.0625;
    for (var i = 0; i < n; i++) s += (i * 0.5 - 1.25) / 2;
    return s;
}

function floatPhi(n, x) {
    var s = x, t = 0.25;
    for (var i = 0; i < n; i++) {
        if (s < i) t = i + 0.75;
        else t = 0.5 - i;
        s += t;
    }
    return s;
}

function mixedPhi(n) {
    var s = 0, t = 0;
    for (var i = 0; i < n; i++) {
        if (i & 1) t = i + 0.25;
        else t = i;
        s += t;
    }
    return s;
}

function floatCmp(n, x) {
    var score = 0;
    for (var i = 0; i < n; i++) {
        if (x < 0.5) score += 1;
        if (x > 0.5) score += 2;
        if (x <= 0.5) score += 4;
        if (x >= 0.5) score += 8;
        if (x === 0.5) score += 16;
        if (x !== 0.5) score += 32;
        if (x) score += 64;
    }
    return score;
}

function floatTruth(n, x) {
    var score = 0;
    for (var i = 0; i < n; i++) {
        if (x) score++;
        // Keep !x as an actual boolean on the operand stack.
        if ((i & 1) ? !x : i < n) score += 4;
    }
    return score;
}

function floatScale(n, x) {
    var s = x;
    for (var i = 0; i < n; i++) s *= 0.5;
    return s;
}

function negate(n, x) {
    var y = 0;
    for (var i = 0; i < n; i++) y = -x;
    return y;
}

function floatDiv(n, x) {
    var s = 0.25;
    for (var i = 0; i < n; i++) s = (i + 0.5) / x;
    return s;
}

function dense(n, a) {
    var s = 0;
    for (var i = 0; i < n; i++) s += a[i];
    return s;
}

function lengthSum(n, a) {
    let s = 0;
    for (let i = 0; i < a.length; i++) s += a[i];
    return s;
}

function transform(n, a) {
    let s = 0;
    for (let i = 0; i < a.length; i++) {
        const x = a[i];
        a[i] = -x;
        s += x * x;
    }
    return s;
}

function arrayCheckpoint(n, a) {
    var s = 0.25, audit = 0;
    for (var i = 0; i < n; i++) {
        // The array read may exit with prior writes and live stack operands.
        audit += i;
        s = 0.5 + (s + a[i]);
    }
    return [s, audit];
}

function overwrite(n, a) {
    var audit = 0;
    for (var i = 0; i < n; i++) {
        // If the second store exits, replaying this increment is observable.
        a[0] = a[0] + 1;
        audit += i;
        a[i + 1] = i + 0.25;
    }
    return audit;
}

function copy(n, a, b) {
    for (var i = 0; i < n; i++) b[i] = a[i];
}

function alias(n, a, b) {
    var s = 0.125;
    for (var i = 0; i < n; i++) {
        a[i & 7] = b[(i + 1) & 7] + 0.25;
        s += b[i & 7];
    }
    return s;
}

function delayedWrite(n, a) {
    "use strict";
    // The first write happens after the OSR threshold.
    for (var i = 0; i < n; i++) {
        if (i > 16) a[i] = 0.25;
    }
    return a[23];
}

function field(n, x) {
    var s = x, obj = {value: 3};
    for (var i = 0; i < n; i++) s += obj.value;
    return s;
}

function propertySum(n, obj) {
    var s = 0.125;
    for (var i = 0; i < n; i++) s += obj.value;
    return s;
}

function point(n, p) {
    var s = 0.125;
    for (var i = 0; i < n; i++) s += p.x - p.y;
    return s;
}

function objectLength(n, obj) {
    var s = 0;
    for (var i = 0; i < n; i++) s += obj.length;
    return s;
}

function shapeChanges() {
    const obj = {value: 2.5};
    print(propertySum(32, obj), propertySum(32, {value: -1.75}));
    obj.value = 8;
    print(propertySum(32, obj));
    obj.value = 1.25;
    print(propertySum(32, obj));
    obj.extra = 100;
    delete obj.value;
    print(propertySum(32, obj));
    obj.value = -3.5;
    print(propertySum(32, obj), propertySum(32, {extra: 200, value: 3}));
}

function shapeEffects() {
    const obj = {value: 2};
    print(propertySum(32, obj));
    let calls = 0;
    Object.defineProperty(obj, "value", {configurable: true, get() { return ++calls; }});
    print(propertySum(32, obj), calls);
    if (calls !== 32) throw Error("own getter count");
    delete obj.value;
    Object.setPrototypeOf(obj, {get value() { calls++; return 5; }});
    print(propertySum(32, obj), calls);
    if (calls !== 64) throw Error("inherited getter count");
    const proxy = new Proxy({value: 3}, {get(target, key) {
        if (++calls === 83) throw Error("proxy");
        return target[key];
    }});
    log(propertySum, 32, proxy);
    if (calls !== 83) throw Error("proxy trap count");
}

function shapeValues() {
    const obj = {value: 1.5};
    print(propertySum(32, obj));
    let calls = 0;
    obj.value = {valueOf() { calls++; return 4; }};
    print(propertySum(32, obj), calls);
    if (calls !== 32) throw Error("valueOf count");
    ["x", 1n, Symbol(), NaN, Infinity, -0, 3.5].forEach(value => {
        obj.value = value;
        log(propertySum, 32, obj);
    });
}

// Use direct calls or Array.map so the driver has no hot JS loop.
function entryMath(x) {
    if (x < 0) return x - 1;
    var y = x * 3;
    if (x & 1) y = y * 0.5;
    else y += 4;
    return y + x;
}

function entryBool(x) {
    return x < 1.5;
}

function entryBoolExit(x) {
    var check = x > 0;
    var s = x + 1;
    if (s < 0) return false;
    return check; // Still a boolean when the add overflows.
}

// Missing trailing argument forces a copied argument buffer. The returned
// object must keep its own reference after the call frees that buffer.
function entryRef(p, unused) {
    return p;
}

function entryLoop(n) {
    var s = 0;
    for (var i = 0; i < n; i++) s += i * 0.5;
    return s;
}

function entryNested(n) {
    var i = 0, j = 0, s = 0;
    while (i < n) {
        j = 0;
        while (j <= i) s += i + j++;
        i++;
    }
    return s;
}

function entryGuard(x) {
    var y = x + 1;
    return y * 2;
}

function entryBackoff(data, index) {
    return data[index];
}

function entryOverflow(p, x) {
    p.count++;
    // The object and 0.5 are live on the operand stack at the inner add.
    // Reexecuting the whole function would increment count twice.
    p.result = 0.5 + (x + 1);
    return p.result;
}

function entryArray(p, a, i) {
    p.count++;
    p.result = p.count + a[i];
    return p.result;
}

function entryRead(p) {
    return p.x;
}

function entryWrite(p) {
    p.x += 2;
    return p.x;
}

function entryMethod(x) {
    "use strict";
    this.count++;
    this.result = x + 1;
    return this;
}

function entryAlias(a, b, x) {
    var old = b.x;
    a.x = x + 0.5;
    return b.x - old;
}

function entryAssign(p, value) {
    return p.x++ + (p.y = value);
}

function entryStore(p, x) {
    "use strict";
    p.x = x;
}

function storeEffects() {
    const p = {x: 1};
    entryStore(p, 2);
    entryStore(p, 3);
    entryStore(p, 4);
    print(entryStore(p, 5), p.x, entryStore(p, 6), p.x);
    Object.defineProperty(p, "x", {writable: false});
    try { entryStore(p, 7); } catch (e) { print(e.name, p.x); }
    let calls = 0, value = 0;
    Object.defineProperty(p, "x", {
        get() { throw Error("unexpected getter"); },
        set(x) { calls++; value += x; }
    });
    entryStore(p, 8);
    entryStore(Object.create(p), 9);
    const proxy = new Proxy({}, {
        set(target, key, x) { calls++; value += x; throw Error("proxy"); }
    });
    try { entryStore(proxy, 10); } catch (e) { print(e.message, calls, value); }
    const missing = {};
    entryStore(missing, 11);
    const boxed = {x: {value: 12}};
    entryStore(boxed, 13);
    Object.defineProperty(p, "x", {writable: true, value: 14});
    entryStore(p, 15);
    print(missing.x, boxed.x, p.x);
}

function storeLoop(n, p, q) {
    var s = 0;
    for (var i = 0; i < n; i++) {
        p.x += 0.5;
        q.x += p.x;
        s += p.x;
    }
    return s;
}

function typedRead(n, a) {
    var s = 0.125;
    for (var i = 0; i < a.length; i++) s += a[i];
    return s;
}

function typedIntWrite(n, a) {
    var s = 0.125;
    for (var i = 0; i < n; i++) {
        a[i] = i * 1951457 - 30000000;
        s += a[i];
    }
    return s;
}

function typedFloatWrite(n, a) {
    var s = 0.125;
    for (var i = 0; i < n; i++) {
        a[i] = i / 7 - 3.5;
        s += a[i];
    }
    return s;
}

function typedViews(kind, T) {
    // Keep the same element kind at this site while changing offset and length.
    const limits = [-2147483648, -32769, -128, -1, 0, 1.25, 127.5, 255.875,
                    32768, 65535, 2147483648, 4294967295];
    const buf = T.from({length: 72}, (_, i) => limits[i % limits.length]);
    const a = buf.subarray(3, 67);
    if (kind === "typedRead") {
        print(typedRead(0, a), typedRead(0, buf.subarray(6, 60)));
    } else {
        const store = kind === "typedCast" || T === Float32Array || T === Float64Array
            ? typedFloatWrite : typedIntWrite;
        print(store(a.length, a), numbers(Array.from(buf)));
    }
}

function typedLength() {
    const a = new Int32Array(64).fill(1);
    print(typedRead(0, a));
    let calls = 0;
    Object.defineProperty(a, "length", {configurable: true, value: 12});
    print(typedRead(0, a));
    Object.defineProperty(a, "length", {get() { calls++; return 18; }});
    print(typedRead(0, a), calls);
    if (calls !== 19) throw Error("own length getter count");
    delete a.length;
    const proto = Object.create(Int32Array.prototype);
    Object.defineProperty(proto, "length", {get() { calls++; return 15; }});
    Object.setPrototypeOf(a, proto);
    print(typedRead(0, a), calls);
    if (calls !== 35) throw Error("inherited length getter count");
}

function typedPrototype() {
    const a = new Uint16Array(64).fill(2);
    print(typedRead(0, a));
    // The view keeps its own shape when the standard prototype changes.
    const proto = Object.getPrototypeOf(Uint16Array.prototype);
    const length = Object.getOwnPropertyDescriptor(proto, "length");
    let calls = 0;
    try {
        Object.defineProperty(proto, "length", {get() { calls++; return 20; }});
        print(typedRead(0, a), calls);
        if (calls !== 21) throw Error("prototype chain guard");
    } finally {
        Object.defineProperty(proto, "length", length);
    }
    print(typedRead(0, a));
}

function typedResize() {
    const buffer = new ArrayBuffer(128, {maxByteLength: 256});
    const tracking = new Uint16Array(buffer, 8), fixed = new Uint16Array(buffer, 8, 50);
    tracking.fill(3);
    print(typedRead(0, tracking), typedRead(0, fixed));
    buffer.resize(64);
    print(typedRead(0, tracking), typedRead(0, fixed));
    buffer.resize(196);
    tracking.fill(2);
    print(typedRead(0, tracking), typedRead(0, fixed));
}

function typedAlias() {
    const buf = Float64Array.from({length: 45}, (_, i) => i + 0.25);
    const src = buf.subarray(2, 42), dst = buf.subarray(3, 43);
    // Each store overwrites the next input. Reversing them changes the result.
    copy(40, src, dst);
    print(numbers(Array.from(buf)));
    buf.set([NaN, -0, Infinity, -Infinity], 25);
    copy(40, dst, src);
    print(numbers(Array.from(buf)));
}

function typedFallback() {
    function last(n, a) {
        var x = 0;
        for (var i = 0; i < n; i++) x = a[i];
        return x;
    }
    log(last, 32, new BigInt64Array(32).fill(-1n));
    log(last, 32, new BigUint64Array(32).fill(9n));
    log(last, 32, new Float16Array(32).fill(0.5));
    if (typeof SharedArrayBuffer !== "undefined")
        log(last, 32, new Int32Array(new SharedArrayBuffer(128)).fill(7));
}

function remainder(n, x) {
    var s = x;
    for (var i = 0; i < n; i++) s += i % 7;
    return s;
}

function call(n, fn) {
    var s = 0;
    for (var i = 0; i < n; i++) s += fn(i);
    return s;
}

// Small straight-line and branching leaves can both be inlined.
function linear(x, y) {
    return (x + y) * 0.5;
}

function signedStep(x, y) {
    if (x < 0) return x - y;
    return x + y;
}

// The long negative path keeps this leaf above the inline budget. This
// exercises the native call ABI alongside the equivalent small branch.
function largeStep(x, y) {
    if (x < 0) {
        const d = x - x;
        return x-y+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d;
    }
    return x + y;
}

function applyStep(fn, x) {
    return fn(x, 0.5) + x;
}

function tailStep(fn, x) {
    return fn(x, 0.5);
}

function globalStep(x) {
    return globalMetric(x) * 2;
}

function globalScore(x) {
    return globalStep(x) + 3;
}

function invokeHook(x) {
    return x + globalHook();
}

function exerciseCapture(currentStep) {
    // Shared closure variable loaded by get_var_ref.
    function capturedStep(x) {
        return currentStep(x, 0.5) + 1;
    }
    print([1, 2, 3, -2, 0, 3].map(capturedStep));
    currentStep = linear;
    print(capturedStep(4));
    currentStep = signedStep;
    print(capturedStep(-4));
}

function mixedSteps(f, g, x) {
    // Keep the outer callee and partial expression live across both calls.
    return 0.25 + f(g(x, 0.125), 0.75) + g(x, 1.25);
}

function differentArities(f, g, x) {
    if (x < 0) return f(x);
    return g(x, 0.25);
}

function storeStep(p, fn, x) {
    p.count++;
    // Restore p, the FP constant, fn and both arguments on overflow.
    // A fractional store keeps p.value's representation stable on retry.
    p.value = 2.125 + fn(x, 1);
    return p.value + 0.375;
}

function objectSteps(fn, a, b, k) {
    // Both arguments may refer to one object. Each leaf has to observe
    // the values at its own call site, including stores via the alias.
    a.x += k;
    const r = fn(a, b, k);
    b.x -= 0.25;
    return r + fn(a, b, k);
}

function invokeMethod(o, p) {
    return o.score(p, 0.5) + 0.25;
}

function pointScore(p, scale) {
    return (this.x - p.x) * scale + this.y - p.y;
}

function methodLoop(o, p, n) {
    let s = 0.25;
    for (let i = 0; i < n; i++) {
        p.x += 0.5;
        s += o.score(p, i);
    }
    return s;
}

function spillStep(fn, n, bias) {
    // More live values than registers in either the integer or FP bank.
    var a=bias+1, b=bias+2, c=bias+3, d=bias+4, e=bias+5, f=bias+6;
    var g=bias+7, h=bias+8, j=bias+9, k=bias+10, l=bias+11, m=bias+12;
    var p=bias+13, q=bias+14, r=bias+15, t=bias+16, s=0.125;
    for (var i = 0; i < n; i++) {
        a += i;
        s += a + fn(i - 16, 0.5) + b + c + d + e + f + g + h
             + j + k + l + m + p + q + r + t;
    }
    return s;
}

function multiply(n, x) {
    var s = x;
    for (var i = 0; i < n; i++) s *= i - 8;
    return s;
}

function effects(n, obj) {
    var s = 0;
    try {
        for (var i = 0; i < n; i++) s += obj.value;
    } catch (e) {
        return [s, i, e.message];
    }
    return s;
}

function log(fn, n, x) {
    try {
        const y = fn(n, x);
        print(typeof y, Object.is(y, -0) ? "-0" : String(y));
    } catch (e) {
        print("throw", e.name, e.message);
    }
}

function numbers(values) {
    return values.map(x => Object.is(x, -0) ? "-0" : String(x)).join(",");
}

function guards() {
    log(sum, 1000, 1);
    [80.5, "60", NaN, undefined].forEach(n => log(sum, n, 0));
    [-0, 0.5, NaN, Infinity, -Infinity, "x", 1n, Symbol()].forEach(x => log(sum, 24, x));
    let count = 0;
    log(sum, { valueOf() { count++; return 80; } }, 1);
    if (count !== 81) throw Error("replayed conversion");
    count = 0;
    log(sum, { valueOf() { if (++count === 17) throw Error("stop"); return 80; } }, 1);
    if (count !== 17) throw Error("missed throw");
    log(sum, 1000, 1);
}

function arrayEffects() {
    let calls = 0;
    const a = Array.from({length: 40}, (_, i) => i);
    a[19] = { valueOf() { calls++; a[20] = 100; return 2.25; } };
    print(arrayCheckpoint(40, a), calls);
    if (calls !== 1) throw Error("replayed conversion");
    a[19] = { valueOf() { calls++; throw Error("coerce"); } };
    log(arrayCheckpoint, 40, a);
    if (calls !== 2) throw Error("replayed throw");
    a[19] = 1n;
    log(arrayCheckpoint, 40, a);
    a[19] = "x";
    log(arrayCheckpoint, 21, a);
}

function arraySources() {
    const a = Array.from({length: 24}, (_, i) => i + 1);
    print(lengthSum(0, a));
    let reads = 0;
    const proxy = new Proxy(a, {get(target, key, receiver) {
        reads++;
        return Reflect.get(target, key, receiver);
    }});
    print(lengthSum(0, proxy), reads);
    if (reads !== 49) throw Error("proxy trap count");
    print(lengthSum(0, new Int32Array(a)), lengthSum(0, "123456789"));
    // A hole in the middle and a dense prefix shorter than .length.
    const hole = a.slice();
    delete hole[13];
    print(lengthSum(0, hole));
    const proto = Object.create(Array.prototype);
    let getters = 0;
    Object.defineProperty(proto, 24, {get() { getters++; return 7; }});
    Object.setPrototypeOf(a, proto);
    a.length = 25;
    print(lengthSum(0, a), getters);
    if (getters !== 1) throw Error("prototype getter count");
    a.length = 24;
    print(lengthSum(0, a));
}

function bench(fn) {
    const n = 60000, reps = 48;
    let arg = 11;
    if (name === "i32Read") arg = Int32Array.from({length: n}, (_, i) => i & 7);
    else if (name === "f64Read") arg = Float64Array.from({length: n}, (_, i) => (i & 7) + 0.5);
    else if (name === "f32Scale") arg = Float32Array.from({length: n}, (_, i) => (i & 7) + 0.5);
    else if (fn === point) arg = {x: 2.5, y: 0.125};
    else if (fn === lengthSum || fn === transform)
        arg = Array.from({length: n}, (_, i) => (i & 7) + 0.5);
    let t = performance.now();
    const first = fn(n, arg);
    const firstUs = (performance.now() - t) * 1000;
    let check = 0;
    for (let i = 0; i < 4; i++) fn(n, arg);
    t = performance.now();
    for (let i = 0; i < reps; i++) check += fn(n, arg);
    const ns = (performance.now() - t) * 1e6 / (reps * n);
    if (check !== first * reps) throw Error("unstable result");
    print(JSON.stringify({first, firstUs, ns}));
}

const name = scriptArgs[1];
const kernel = {sum, letAdd, letSub, countdown, doWhile, merge, stackPhi, bits, swap,
                access, floatMath, floatScale, floatDiv, lengthSum, transform, field, point,
                i32Read: typedRead, f64Read: typedRead, f32Scale: transform, remainder}[name];
if (scriptArgs[2] === "bench") {
    bench(kernel);
} else if (name === "cold") {
    print(sum(3, 0));
} else if (name === "entryMath") {
    print([-1, 0, 1, 2, -3, 4, 5, 6, -8, 7].map(entryMath));
} else if (name === "entryBool") {
    print([0.5, 0.5, 0.5, 0.5, 1.5, -0, NaN, -Infinity, Infinity].map(entryBool));
} else if (name === "entryBoolExit") {
    print([1, 1, 1, 1, 1, 2147483647, -2].map(entryBoolExit));
} else if (name === "entryRef") {
    const a = {x: 1}, b = {x: 2};
    print(entryRef(a) === a, entryRef(b) === b, entryRef(a) === a,
          entryRef(a) === a, entryRef(b) === b, entryRef({x: 13}).x);
} else if (name === "entryLoop") {
    // Warm up at the entry before the first taken backedge.
    print([0, 0, 0, 0, 1, 3, 0, 32, 17].map(entryLoop));
} else if (name === "entryNested") {
    print([0, 0, 0, 0, 1, 2, 4, 8, 16].map(entryNested));
} else if (name === "entryGuard") {
    let calls = 0;
    print(entryGuard(1), entryGuard(2), entryGuard(3), entryGuard(4), entryGuard(5),
          entryGuard(), entryGuard({valueOf() { calls++; return 11; }}), calls, entryGuard(6));
} else if (name === "entryBackoff") {
    // Four exits skip 16 calls. A failed retry doubles that window to 32.
    // One successful return must reset it to 16 on the next streak.
    const read = entryBackoff.bind(null, [7, "x"]);
    const block = [1, 1, 1, 1, ...new Array(16).fill(0)];
    const input = [0, 0, 0, 0, 0, ...block, 1, ...new Array(32).fill(0), 0, ...block, 0];
    print(input.map(read).join(""));
} else if (name === "entryConstructor") {
    // A constructor returning a primitive must still yield its new instance.
    function C(x) { return x + 1; }
    print(new C(1) instanceof C, new C(2) instanceof C, new C(3) instanceof C,
          new C(4) instanceof C, new C(5) instanceof C);
} else if (name === "entryOverflow") {
    const p = {count: 0, result: 0.25};
    print(entryOverflow(p, 1), entryOverflow(p, 2), entryOverflow(p, 3),
          entryOverflow(p, 4), entryOverflow(p, 5), entryOverflow(p, 2147483647),
          p.count, p.result, entryOverflow(p, 6), p.count);
} else if (name === "entryArray") {
    const p = {count: 0, result: 0.25};
    let calls = 0;
    const a = [3, {valueOf() { calls++; p.count += 10; return 2; }}];
    print(entryArray(p, a, 0), entryArray(p, a, 0), entryArray(p, a, 0),
          entryArray(p, a, 0), entryArray(p, a, 0), entryArray(p, a, 1),
          p.count, calls, entryArray(p, a, 0), p.count);
} else if (name === "splitBackedges") {
    let events = 0;
    function tick(i) { events += i; }
    function run(n) {
        var total = 0, i = 0;
        while (i < n) {
            ++i;
            if (i < 32) { tick(i); continue; }
            total += i;
        }
        return total;
    }
    print(run(160), events);
} else if (name === "inlineGlobalTree") {
    function total() {
        var sum = 0;
        for (var i = 0; i < 128; ++i) sum += globalScore(i);
        return sum;
    }
    const add = x => x + 1;
    globalThis.globalMetric = add;
    print(total());
    globalThis.globalMetric = x => x - 1;
    print(total());
    let reads = 0;
    Object.defineProperty(globalThis, "globalMetric", {
        configurable: true, get() { reads++; return add; }
    });
    print(total(), reads);
    delete globalThis.globalMetric;
    try { total(); } catch (e) { print(e.name); }
    globalThis.globalMetric = add;
    print(total());
} else if (name === "inlineTree") {
    function make() {
        function unit(s, i) { return s.charCodeAt(i) + s.length; }
        function read(o, i) { return unit(o.inner.text, i) * 2; }
        function bonus(o) { return o.inner.extra; }
        function score(o, i) {
            var x = read(o, i) + bonus(o);
            return x < 160 ? x + 3 : x + 5;
        }
        return {score, unit, set(fn) { unit = fn; }};
    }
    function sum(f, o) {
        var total = 0;
        for (var i = 0; i < 128; i++) total += f(o, i & 3);
        return total;
    }
    const family = make(), o = {inner: {text: "Ax\u4e2d\ud83d\ude0d", extra: 13}};
    let hits = 0;
    print(sum(family.score, o));
    family.set(function(text, i) { hits++; return i; });
    print(sum(family.score, o), hits);
    family.set(family.unit);
    o.inner.text = "abcd";
    print(sum(family.score, o), hits);
} else if (name === "inlineMethodTree") {
    function make(leaf) {
        function blend(x, y) { return leaf(y, x) * 2; }
        return function score(i) { return blend(this.offset, i) + 1; };
    }
    function sum(o) {
        var total = 0;
        for (var i = 0; i < 64; ++i) total += o.score(i);
        return total;
    }
    const add = make((x, y) => x + y), sub = make((x, y) => x - y);
    const o = {score: add, offset: 0.25};
    print(sum(o));
    // Both the method and blend retain the same bytecode IDs.
    o.score = sub;
    print(sum(o));
    o.score = add;
    print(sum(o));
} else if (name === "inlineTreeExit") {
    function make() {
        function at(i, s) { return s.charCodeAt(i) + s.length; }
        function middle(s, i) { return at(i, s); }
        return function read(i, s) { return middle(s, i) + 1; };
    }
    function sum(f, s, state) {
        var total = 0;
        for (var i = 0; i < 64; ++i) {
            state.hits++;
            total += f(i & 3, s);
        }
        return total;
    }
    const fn = make(), state = {hits: 0};
    print(sum(fn, "abcd", state), state.hits);
    print(sum(fn, "abc", state), state.hits);
    print(sum(fn, "efgh", state), state.hits);
} else if (name === "inlineTreeOverflow") {
    function make() {
        function inc(x) { return x + 1; }
        function middle(x) { return inc(x) + 2; }
        return function read(x) { return middle(x) + 3; };
    }
    function apply(f, n, o) {
        o.hits++;
        return f(n);
    }
    const f = make(), o = {hits: 0};
    print(apply(f, 1, o), apply(f, 2, o), apply(f, 3, o), apply(f, 4, o));
    print(apply(f, 2147483647, o), apply(f, 2147483645, o), apply(f, 2147483642, o));
    print(apply(f, 5, o), o.hits);
} else if (name === "inlineOptions") {
    function read(o, i) {
        if (o.options.wide) return o.input.charCodeAt(i) + 1;
        return o.input.charCodeAt(i);
    }
    function sum(fn, o) {
        var total = 0;
        for (var i = 0; i < 64; i++) total += fn(o, i);
        return total;
    }
    const o = {input: "a".repeat(64), options: {wide: false}};
    print(sum(read, o));
    o.options.wide = true;
    print(sum(read, o));
    let hits = 0;
    Object.defineProperty(o.options, "wide", {get() { hits++; return false; }});
    print(sum(read, o), hits);
    o.options = {wide: false};
    print(sum(read, o), hits);
} else if (name === "inlineClosureTDZ") {
    function make(early) {
        function add(n) {
            captured;
            if (n < 1000) return n + 1;
            return n + 2;
        }
        if (early) return add;
        let captured = function() {};
        return add;
    }
    function run(f, n) {
        let sum = 0;
        for (let i = 0; i < n; ++i) sum += f(i);
        return sum;
    }
    // Both functions share bytecode. Only one initialized its binding.
    const ready = make(false), early = make(true);
    new Array(40).fill(1).map(ready);
    new Array(8).fill(64).map(run.bind(null, ready));
    try { print(run(early, 10)); } catch (e) { print(e.name); }
    print(run(ready, 10));
} else if (name === "inlineShallowHelper") {
    function make() {
        function helper(n) { return n.id; }
        return function test(n, i) {
            var value = helper(n);
            if (i < 512) return value + 1;
            return String(i).length;
        };
    }
    function sum(f, n) {
        var total = 0;
        for (var i = 0; i < 128; i++) total += f(n, i);
        return total;
    }
    const test = make(), n = {id: 42};
    new Array(40).fill(n).map(test);
    print(sum(test, n));
} else if (name === "inlineRing") {
    function ring() {
        const list = Array.from({length: 96}, (_, id) => ({id, prev: null, next: null}));
        list.forEach((node, i) => {
            node.prev = list[(i + 95) % 96];
            node.next = list[(i + 1) % 96];
        });
        return list;
    }
    function makeTest(state) {
        function helper(n) { return n.prev.id + n.next.id; }
        state.replace = f => { helper = f; };
        return function eligible(n, min) {
            var neighbors = helper(n);
            if (n.id < min) return neighbors < 0;
            state.slow++;
            return String(n.id).length > 0;
        };
    }
    function walk(node, eligible, min) {
        var a, b, end = node;
        do {
            a = node.prev;
            b = node.next;
            if (eligible(node, min)) break;
            node = b;
        } while (node !== end);
        return [node.id, a.id, b.id];
    }
    const state = {slow: 0}, test = makeTest(state);
    const list = ring();
    new Array(40).fill(list[0]).forEach(n => test(n, 1));
    // A complete cycle must preserve a and b from the final iteration.
    print(walk(list[0], test, 96), walk(list[0], test, 47), state.slow);
    list[22].padding = 99;
    print(walk(list[0], test, 29), state.slow);
    const changed = ring();
    let hits = 0;
    // Read once in walk and once again in helper after the layout changes.
    Object.defineProperty(changed[33], "next", {get() { hits++; return changed[40]; }});
    print(walk(changed[0], test, 35), hits, state.slow);
    const alias = ring();
    alias[44].prev = alias[44].next;
    print(walk(alias[0], test, 44), state.slow);
    // The sum at node 27 must stay positive, even when it exceeds INT32_MAX.
    const overflow = ring();
    overflow[28].id = 2147483647;
    print(walk(overflow[0], test, 40), state.slow);
    // Keep the same callback and shapes, but replace its captured helper.
    state.replace(n => n.id === 13 ? -1 : 1);
    print(walk(alias[0], test, 40), state.slow);
} else if (name === "inlineHotPrefix") {
    function makeClassifier(state) {
        return function classify(c) {
            if (c < 128) return c + 1;
            state.hits++;
            return (state.prefix + String.fromCharCode(c)).length;
        };
    }
    function sum(f, p, input) {
        var text = input.trim(), total = 0;
        for (var i = 0; i < text.length; i++) {
            p.count++;
            total += f(text.charCodeAt(i));
        }
        return total;
    }
    const state = {prefix: "#", hits: 0, count: 0};
    const classify = makeClassifier(state), run = sum.bind(null, classify, state);
    // Only the ASCII part of classify has returned during warmup.
    new Array(40).fill(65).map(classify);
    print(run(" AAAAAAAAAAAAAAA\u4e2d "), state.hits, state.count);
    // Four consecutive non-ASCII calls exit without a native backedge.
    // Skip the final loop test and the next fifteen visits, then retry.
    print(run("A" + "\u4e2d".repeat(4)), new Array(15).fill("A\u4e2d").map(run).join(","),
          state.hits, state.count);
    print(run("BBBBBBBB"), state.hits, state.count);
} else if (name === "inlineStringLoop") {
    function code(s, i) { return s.length + s.charCodeAt(i); }
    function sum(f, s) {
        var total = 0;
        for (var i = 0; i < 128; i++) total += f(s, i & 3);
        return total;
    }
    // The same OSR version sees both representations, including a surrogate pair.
    print(sum(code, "A\xff\0Z"), sum(code, "\u4e2d\ud83d\ude03?"));
} else if (name === "inlineStringBranch") {
    function choose(a, b, i) {
        if (i & 1) return a.charCodeAt(1);
        return b.charCodeAt(0) + b.length;
    }
    // The callee's slot numbers must be mapped to the original arguments.
    function run(f, b, a, i) { return f(a, b, i) + 1; }
    const apply = run.bind(null, choose, "\u4e2d", "AB");
    print([0, 1, 2, 3, 4, 5, 6].map(apply));
    print(run(choose, "A", "B\u0100", 1), run(choose, "AB", "xy", 0));
} else if (name === "inlineStringExit") {
    function code(s, i) { return s.length + s.charCodeAt(i + 1); }
    function drive(f, p, s, i) {
        p.count++;
        return f(s, i) + p.count;
    }
    const p = {count: 0}, read = drive.bind(null, code, p, "wX");
    // Replaying the caller's store or losing the pending call changes count.
    print([0, -1, 0, -1, 0, 1, 0, 2147483647, -1].map(read), p.count);
} else if (name === "inlineStringTarget") {
    function code(s, i) { return s.charCodeAt(i); }
    function drive(f, s, i) { return f(s, i) + 1; }
    const saved = String.prototype.charCodeAt, run = drive.bind(null, code, "XYZ", 1);
    print(run(), run(), run(), run(), run());
    let hits = 0;
    String.prototype.charCodeAt = function(i) { hits++; return this.length + i; };
    print(run(), hits);
    Object.defineProperty(String.prototype, "charCodeAt", {
        configurable: true, get() { hits++; return saved; }
    });
    print(run(), hits);
    Object.defineProperty(String.prototype, "charCodeAt", {value: null, writable: true});
    try { run(); } catch (e) { print(e.name); }
    String.prototype.charCodeAt = saved;
    print(run(), hits);
} else if (name === "inlineNestedLoop") {
    function value(box) { return box.inner.x + box.inner.y; }
    function sum(f, box, q) {
        var s = 0;
        for (var i = 0; i < 64; i++) {
            q.x++;
            s += f(box);
        }
        return s;
    }
    // The initial guard sees distinct objects. Later the store aliases the
    // nested read, including after changing the child's field offsets.
    const a = {x: 2, y: 3}, b = {y: 7, x: 4}, box = {inner: a};
    print(sum(value, box, b), sum(value, box, a), a.x, b.x);
    box.inner = b;
    print(sum(value, box, b), a.x, b.x);
} else if (name === "inlineNestedGuard") {
    function value(box) { return box.head.inner.x; }
    function drive(f, p) {
        p.count++;
        return f(p) + p.count;
    }
    const p = {head: {inner: {x: 2}}, count: 0}, run = drive.bind(null, value, p);
    print(run(), run(), run(), run(), run());
    p.head = {inner: {pad: 8, x: 4}};
    print(run(), p.count);
    let hits = 0;
    p.head = {get inner() { hits++; return {x: 7}; }};
    print(run(), hits, p.count);
    p.head = {inner: new Proxy({x: 12}, {get(o, k) { hits++; return o[k]; }})};
    print(run(), hits, p.count);
    p.head = null;
    try { run(); } catch (e) { print(e.name, p.count); }
    p.head = {inner: {x: 12}};
    print(run(), hits, p.count);
} else if (name === "inlineNestedString") {
    function read(p, i) { return p.inner.s.charCodeAt(i); }
    function drive(f, box, i) { return f(box, i) + 1; }
    const box = {inner: {s: "AB"}}, apply = drive.bind(null, read, box);
    print([0, 1, 0, 1, 0].map(apply));
    box.inner = {s: "X\u0100"};
    print(apply(1), apply(2), apply(0));
    let hits = 0;
    box.inner = {get s() { hits++; return "cd"; }};
    print(apply(0), hits);
} else if (name === "inlineMixedPaths") {
    function code(s, i) { return s.charCodeAt(i); }
    function score(p) { return p.inner.x + p.inner.y; }
    function run(f, g, p, s, i) {
        p.inner.x++;
        return f(s, i) + g(p) + f(p.inner.s, i);
    }
    const box = {inner: {x: 1, y: 3, s: "B\u0100"}};
    const read = run.bind(null, code, score, box, "A\u4e2d");
    // The final call can fail after the first two have committed.
    print([0, 1, 0, 1, 0].map(read), box.inner.x);
    box.inner.s = "Q";
    print(read(1), read(0), box.inner.x);
} else if (name === "partialScratch") {
    function scan(o) {
        var ch;
        while (o.i < o.s.length) {
            if (o.i === o.stop) return String(ch);
            ch = o.s.charCodeAt(o.i);
            if (ch === 88) return 7;
            ++o.i;
        }
        return 8;
    }
    function earlyRead(o) {
        var ch;
        while (o.i < o.s.length) {
            if (o.i === o.stop) return ch;
            ch = o.s.charCodeAt(o.i);
            ++o.i;
        }
        return 8;
    }
    function test(f, s, stop) {
        const o = {i: 0, s, stop};
        return f(o) + "/" + o.i;
    }
    // A side exit before the assignment observes undefined on the first
    // visit and the previous code unit after a completed backedge.
    const read = test.bind(null, scan);
    print(read("a", 2), read("b", 2), read("X", 2), read("aX", 3), read("abc", 4));
    print(read("ca", 0), read("aX", 1), read("a\u4e2dZ", 2));
    // A direct bytecode read before assignment cannot assume a fixed tag.
    const early = test.bind(null, earlyRead);
    print(early("a", 2), early("b", 2), early("c", 2), early("ca", 0),
          early("aX", 1), early("a\u4e2dZ", 2));
} else if (name === "partialAscii") {
    // The optional argument is only used by the slow Unicode branch.
    function classify(c, astral) {
        if (c < 48) return false;
        if (c < 58) return true;
        if (c < 65) return false;
        if (c < 91) return true;
        if (c < 128) return c >= 97 && c <= 122;
        return (astral || c < 65536) && /\p{Letter}/u.test(String.fromCodePoint(c));
    }
    print(classify(48), classify(65), classify(33), classify(57), classify(60),
          classify(89), classify(0x4e2d), classify(0x10400, true), classify(10));
} else if (name === "partialAlias") {
    function visit(p, i) {
        var node = p.inner, value = node.x + i;
        p.count++;
        if (i >= 0) return value;
        // The continuation must see the original node and a single store.
        p.inner = {x: 90};
        return [node.x, value, p.count].join("/");
    }
    const p = {inner: {x: 7}, count: 0};
    print(visit(p, 0), visit(p, 1), visit(p, 2), visit(p, 3), visit(p, 4),
          visit(p, -1), visit(p, 0), p.count);
} else if (name === "partialWiden") {
    // Widening i removes the charCodeAt specialization on the second
    // SSA pass. No guard for the now-unreachable nested read can survive.
    function read(o, s, x) {
        if (x < 0) return 2;
        var i = o.i;
        o.i = 1.5;
        return s.charCodeAt(i) + o.inner.n;
    }
    const o = {i: 0, inner: {n: 10}}, run = read.bind(null, o, "AB");
    print(run(-1), run(-1), run(-1), run(-1), run(0), o.i, run(0), run(-1));
    let hits = 0;
    o.inner = {get n() { hits++; return 20; }};
    print(run(-1), run(0), hits);
} else if (name === "stringRead") {
    function read(s, i) { return s.length + s.charCodeAt(i); }
    const latin = "A\xff\0", wide = "\u4e2d\ud83d\ude03";
    print(read(latin, 0), read(latin, 1), read(latin, 2), read(latin, 1),
          read(wide, 0), read(wide, 1), read(wide, 2), read(latin, 2));
    print(read(latin, -1), read(latin, 3), read("", 0), read(latin, 0),
          read(latin, 1.5), read(wide, NaN), read(new String("B"), 0));
} else if (name === "stringTarget") {
    function first(s) { return s.charCodeAt(0); }
    const s = "\ud83d\ude03", saved = String.prototype.charCodeAt;
    print(first(s), first(s), first(s), first(s), first(s));
    String.prototype.charCodeAt = String.prototype.codePointAt;
    print(first(s));
    String.prototype.charCodeAt = function(i) { return this.length + i; };
    print(first(s));
    let hits = 0;
    Object.defineProperty(String.prototype, "charCodeAt", {
        configurable: true, get() { hits++; return saved; }
    });
    print(first(s), hits);
    Object.defineProperty(String.prototype, "charCodeAt", {value: saved, writable: true});
    print(first("Z"), hits);
} else if (name === "stringExit") {
    // Overflow occurs with a borrowed primitive and method on the stack.
    function next(i) {
        this.count++;
        return this.input.charCodeAt(i + 1);
    }
    const p = {count: 0, input: "ab"}, run = next.bind(p);
    print(run(0), run(0), run(0), run(0), run(2147483647), p.count);
    p.input = "\u4e2dZ";
    print(run(-1), run(1), run(0), p.count);
    let hits = 0;
    Object.defineProperty(p, "input", {get() { hits++; return "wx"; }});
    print(run(0), p.count, hits);
} else if (name === "nestedRead") {
    function read(p) { return p.inner.x + p.inner.y; }
    const p = {inner: {x: 1, y: 2}}, run = read.bind(null, p);
    print(run(), run(), run(), run(), run());
    p.inner = {x: 4, y: 5};
    print(run());
    p.inner = {pad: 100, y: 8, x: 7};
    print(run());
    let hits = 0;
    p.inner = {get x() { hits++; return 9; }, y: 2};
    print(run(), hits);
    p.inner = new Proxy({x: 11, y: 12}, {
        get(o, k) { hits++; return o[k]; }
    });
    print(run(), hits);
    p.inner = null;
    try { run(); } catch (e) { print(e.name); }
    Object.defineProperty(p, "inner", {get() { hits++; return {x: hits, y: hits}; }});
    print(run(), hits);
} else if (name === "nestedAlias") {
    function update(p, q) {
        var node = p.inner;
        q.x++;
        return node.x + node.y;
    }
    const a = {x: 1, y: 2}, b = {x: 7, y: 8}, p = {inner: a};
    print(update(p, b), update(p, b), update(p, b), update(p, b), update(p, a), a.x);
    p.inner = b;
    print(update(p, b), b.x, update(p, a), a.x);
} else if (name === "nestedIdentity") {
    function linked(p, q) {
        var n = p.next;
        return n.prev === p && n !== q;
    }
    const a = {}, b = {}, c = {};
    a.next = b; b.prev = a; c.prev = a;
    print(linked(a, a), linked(a, a), linked(a, a), linked(a, a), linked(a, b));
    // Replace a node with the same layout, break the link, then restore it.
    a.next = c;
    print(linked(a, b), linked(a, c));
    c.prev = b;
    print(linked(a, b));
    c.prev = a;
    print(linked(a, b));
} else if (name === "nestedStack") {
    // The previous element must survive a failing next load and a slow getter.
    let mask = 1, hits = 0;
    const box = {stack: Array.from({length: 96}, (_, i) => ({flags: 0, index: i}))};
    function lookup(o) {
        var item;
        for (var i = o.stack.length - 1; ; i--) {
            item = o.stack[i];
            if (item.flags & mask) return item;
        }
    }
    box.stack[3].flags = 1;
    box.stack[9].flags = 2.5;
    print(lookup(box).index);
    mask = 2;
    print(lookup(box).index);
    Object.defineProperty(box.stack[72], "flags", {get() { hits++; return 2; }});
    print(lookup(box).index, hits);
} else if (name === "nestedNullTail") {
    function chain(n) { return n ? {index: n, next: chain(n - 1)} : null; }
    function seek(head, n) {
        var p = head;
        for (var i = 0; i < n; i++) {
            p = p.next;
            if (!p) break;
        }
        return p ? p.index : 0;
    }
    // The first OSR attempt sees a terminal node with a null link.
    print(seek(chain(9), 10));
    print(seek(chain(160), 100));
    let p = chain(100), hits = 0;
    Object.defineProperty(p.next.next.next, "next", {get() { hits++; return null; }});
    print(seek(p, 20), hits);
    // Back off after short walks, then resume on the next long chain.
    const short = seek.bind(null, chain(12), 5);
    print(new Array(36).fill(0).map(short).every(x => x === 7));
    print(seek(chain(160), 100));
} else if (name === "nestedWalk") {
    function walk(head) {
        var p = head, sum = 0;
        while (p) {
            sum += p.x;
            p = p.next;
        }
        return sum;
    }
    // Build the list without any bytecode backedges. Only walk can
    // contribute native iterations, and it stays below the entry threshold.
    const nodes = Array.from({length: 128}, (_, i) => ({x: i + 1, next: null}));
    nodes.forEach((p, i) => { p.next = nodes[i + 1] || null; });
    print(walk(nodes[0]));
    let hits = 0;
    nodes[35].next = {pad: -1000, x: 37, next: nodes[37]};
    Object.defineProperty(nodes[66], "x", {get() { hits++; return -67; }});
    Object.defineProperty(nodes[87], "next", {get() { hits++; return nodes[95]; }});
    print(walk(nodes[0]), hits);
    nodes[35].next = nodes[36];
    nodes[55].next = null;
    print(walk(nodes[0]), hits);
} else if (name === "argCoerce") {
    function committed(x, p, y) {
        x = (x * 1.5) | 0;
        p.count++;
        // The second conversion can exit before the next read of x.
        return (y | 0) + x;
    }
    const p = {count: 0}, run = committed.bind(null, 3.25, p);
    print([0.5, 0.5, 0.5, 0.5, 0.5, 2147483648.75, -4294967297.25, NaN, 1.5,
           Infinity, -Infinity, 1.75, -(2 ** 63), 2 ** 63, -0, 1e100].map(run), p.count);
} else if (name === "argSpread") {
    function spread(x, y, ox, oy, scale) {
        x = (x - ox) * scale | 0;
        y = (y - oy) * scale | 0;
        x = (x | (x << 1)) & 0x55555555;
        return x | (y << 1);
    }
    function high(x, y, a, b, z) {
        z = (z - x) * a | 0;
        return (z = (z + y) | 0) + b;
    }
    const steps = [0.25, 1.25, 2.25, 3.25, 4.25, 5.25, -1.75, 2147483648.25];
    print(steps.map(spread.bind(null, 33.5, 17.25, 1.5, -0.5)));
    print(steps.map(high.bind(null, 0.5, 1, 1.25, 2)));
} else if (name === "argCarry") {
    function carry(x, n) {
        while (n > 0) {
            x = x + n;
            n = n - 1;
        }
        return x;
    }
    print([0, 0, 0, 0, 1, 3, 8, 64].map(carry.bind(null, 4)), carry(2147483641, 5));
} else if (name === "entryRead") {
    // Fill the four-layout cache, present a fifth layout, then reuse the first.
    const a = {x: 1}, b = {pad: 10, x: 2}, c = {x: 3, pad: 20};
    const d = {u: 30, v: 40, x: 4}, e = {u: 50, x: 5, v: 60};
    print([a, a, a, a, a, b, c, d, a, b, c, d, e, a].map(entryRead));
} else if (name === "entryWrite") {
    const a = {x: 1}, b = {pad: 10, x: 2}, c = {x: 3, pad: 20};
    print([a, a, a, a, a, b, c, a, b, c].map(entryWrite));
    print(a.x, b.x, b.pad, c.x, c.pad);
} else if (name === "entryMethod") {
    const a = {count: 0, result: 0}, b = {result: 0, count: 0};
    const bound = entryMethod.bind(a);
    bound(1); bound(2); bound(3);
    print(bound(4) === a, entryMethod.call(b, 5) === b, b.count, b.result);
    print(bound(2147483647) === a, a.count, a.result);
    // Keep the borrowed receiver alive on a guard miss and on an exit.
    const c = Object.create({count: 7, result: 1});
    print(entryMethod.call(c, 6) === c, c.count, c.result);
    try { entryMethod.call(null, 0); } catch (e) { print(e.name); }
    print(bound(8) === a, a.count, a.result);
} else if (name === "callInline" || name === "callDirect" || name === "callBranch") {
    const fn = name === "callInline" ? linear : name === "callBranch" ? signedStep : largeStep;
    print([-1, 1, 2, -2, 0, 3, -3, 4].map(applyStep.bind(null, fn)));
} else if (name === "callPhi") {
    // Two paths merge integer and double values before the return.
    function blend(x, y) {
        const t = x < 0 ? 3 : x * y;
        return t * x;
    }
    print(numbers([0.25, 2.5, 3.5, -0.5, -0, NaN, Infinity, -Infinity]
        .map(tailStep.bind(null, blend))));
} else if (name === "callTail") {
    function scale(x, y) { return x * y; }
    print(numbers([0.25, 2.5, 3.5, -0.5, -0, NaN, Infinity, -Infinity]
        .map(tailStep.bind(null, scale))));
} else if (name === "callLarge") {
    // All four parameters are live. A straight-line leaf over the
    // inline budget should still be callable via the native ABI.
    function polynomial(a, b, c, d) {
        return (a+b)*(a-b) + (c+d)*(c-d) + a*d - c*b;
    }
    function invoke(fn, x) { return fn(x, 0.25, x+1, 0.75); }
    print([-1, 1, 2, -2, 0, 3, -3, 4].map(invoke.bind(null, polynomial)));
} else if (name === "callArity") {
    // The missing argument is undefined even if another caller supplied it.
    function missing(x, y, z) { return x + y + z; }
    print([-1, 1, 2, -2, 0].map(applyStep.bind(null, missing)));
} else if (name === "callMixed") {
    print([1, 2, 3, -2, 0, 3, -3, 4].map(mixedSteps.bind(null, linear, signedStep)));
} else if (name === "callArities") {
    print([1, 2, 3, -2, 0, 3, -3, 4].map(differentArities.bind(null, x => x * x, signedStep)));
} else if (name === "callCaptured") {
    exerciseCapture(signedStep);
} else if (name === "callGlobal") {
    const hook = () => 0.25;
    globalThis.globalHook = hook;
    print([1, 2, 3, 4, 5].map(invokeHook));
    let reads = 0;
    Object.defineProperty(globalThis, "globalHook", {
        configurable: true, get() { reads++; return () => -1; }
    });
    print(invokeHook(6), reads);
    Object.defineProperty(globalThis, "globalHook", {value: hook});
    print(invokeHook(7));
} else if (name === "callTarget") {
    const proxy = new Proxy(linear, {apply() { return 42; }});
    print([1, 2, 3, 4, 5].map(applyStep.bind(null, linear)));
    print(applyStep(signedStep, 2), applyStep(proxy, 3), applyStep(linear, 4));
    try { applyStep(null, 2); } catch (e) { print(e.name); }
} else if (name === "callInlineExit" || name === "callDirectExit" || name === "callBranchExit") {
    const p = {count: 0, value: 1};
    const fn = name === "callInlineExit" ? (x, y) => x + y :
               name === "callBranchExit" ? signedStep : largeStep;
    print([1, 2, 3, 4, 5, 2147483647, 7].map(storeStep.bind(null, p, fn)));
    print(p.count, p.value);
} else if (name === "callLoop") {
    print(call(100, i => i & 7));
} else if (name === "callAlternate") {
    function low(x, p) { return x - p.min; }
    function high(x, p) { return p.max - x + 1; }
    function select(f, g, lower, upper) {
        // The inner loop's false edge jumps back to the outer test.
        // Switch callbacks before guarding fields: only low uses min,
        // only high uses max, and neither object has the other field.
        var i, outer = 0, s = 0, compare, point;
        while (outer < 2) {
            compare = outer ? g : f;
            point = outer ? upper : lower;
            outer++;
            i = 0;
            while (i < 64) {
                s += compare(i, point);
                i++;
            }
        }
        return s;
    }
    const lower = {min: 1}, upper = {max: 2};
    print(select(low, high, lower, upper), select(low, high, lower, upper));
} else if (name === "callSpillInt" || name === "callSpillFloat") {
    print(spillStep(largeStep, 64, name === "callSpillInt" ? 2 : 2.125));
} else if (name === "callObject") {
    function diff(a, b, k) { return a.x * k - b.x; }
    const a = {x: 2.5, pad: 7}, b = {pad: 11, x: 3.5};
    const run = objectSteps.bind(null, diff);
    print(run(a, b, 0.5), run(a, b, 0.5), run(a, b, 0.5), run(a, b, 0.5),
          run(a, a, 1.25), run(b, b, 0.5), run(b, a, 1.5));
    print(a.x, b.x, a.pad, b.pad);
} else if (name === "callObjectBranch") {
    function inside(a, b) { return a.x < b.x && a.y < b.y; }
    function test(fn, a, b) { return fn(a, b) ? a.x : b.y; }
    const a = {x: 1, y: 5}, b = {x: 2, y: 6}, c = {x: 3, y: 4};
    const run = test.bind(null, inside);
    print(run(a, b), run(a, b), run(a, b), run(b, a), run(a, c), run(a, b));
} else if (name === "callObjectGuard") {
    function affine(p, x) { return p.x * x + p.y; }
    function read(fn, p) { return fn(p, 2); }
    const p = {x: 2, y: 1}, run = read.bind(null, affine);
    print(run(p), run(p), run(p), run(p), run({y: 7, x: 2}));
    let hits = 0;
    Object.defineProperty(p, "x", {get() { hits++; return 3; }});
    print(run(p), hits);
    const proxy = new Proxy({x: 4, y: 5}, {
        get(target, key) { hits++; return target[key]; }
    });
    print(run(proxy), hits);
    Object.defineProperty(p, "x", {value: 5});
    print(run(p), hits);
} else if (name === "callObjectDirect") {
    // The caller updates x before entering a non-inlined helper. Both
    // the receiver layout and aliasing change after compilation.
    function score(a, b, k) {
        const u = a.x*a.x + b.y*b.y + a.y*b.x + k;
        const v = a.x*b.x - a.y*b.y;
        if (k < 0) return u - v;
        return u + v;
    }
    function update(fn, a, b, k) {
        a.x += k;
        return fn(a, b, k);
    }
    const a = {x: 1.25, y: 3}, b = {y: 2, x: 0.25};
    const run = update.bind(null, score);
    print(run(a, b, 0.5), run(a, b, 0.5), run(a, b, 0.5), run(a, b, 0.5));
    print(run(a, a, -0.5), run(b, b, 0.5), run(b, a, -0.5));
    let hits = 0;
    Object.defineProperty(b, "y", {get() { hits++; return 2; }});
    print(run(a, b, 0.5), hits, a.x, b.x);
    print(run(a, a, -0.5), hits, a.x);
} else if (name === "callMethodDirect") {
    function score(p, k) {
        const dx = this.x + p.x, dy = this.y - p.y;
        const s = dx*dx + dy*dy + k;
        if (k < 0) return s - this.y*p.y;
        return s + this.y*p.y;
    }
    function update(o, p, k) {
        p.x++;
        return o.score(p, k) + 0.25;
    }
    const o = Object.create({score}), p = {x: 0, y: 2};
    o.x = 3; o.y = 4;
    const run = update.bind(null, o);
    print(run(p, 1), run(p, 1), run(p, 1), run(p, 1));
    print(run(o, -1), o.x);
    // The child overflows after the store. A retry must not repeat it.
    p.x = 2147483646;
    print(run(p, 1), p.x);
    p.x = 0;
    o.score = () => 42;
    print(run(p, 1), p.x);
    delete o.score;
    print(run(p, 1), p.x);
} else if (name === "callMethodThisDirect") {
    // The implicit receiver does not consume an explicit argument slot.
    function update(o, x) {
        o.x += 0.5;
        return o.scale(x, 0.25);
    }
    const o = {x: 0.25, y: 3, scale(x, k) {
        const a = this.x + x, b = this.y - k;
        return (a-b)*(a+b) + this.y*k;
    }};
    print([1, 2, 3, 4, 5, -6].map(update.bind(null, o)), o.x);
} else if (name === "callMethodOwn" || name === "callMethodProto") {
    const p = {x: 2, y: 1};
    const proto = {score: pointScore};
    const o = name === "callMethodOwn" ? {score: pointScore} : Object.create(proto);
    o.x = 8; o.y = 3;
    const run = invokeMethod.bind(null, o, p);
    print(run(), run(), run(), run(), run());
    const owner = name === "callMethodOwn" ? o : proto;
    owner.score = function(a, k) { return this.x + a.y + k; };
    print(run());
    owner.score = pointScore;
    print(run());
    let hits = 0;
    Object.defineProperty(owner, "score", {
        configurable: true, get() { hits++; return pointScore; }
    });
    print(run(), hits);
    Object.defineProperty(owner, "score", {value: pointScore, writable: true});
    if (name === "callMethodProto") {
        o.score = () => 42;
        print(run());
        delete o.score;
        Object.setPrototypeOf(o, {score() { return this.y; }});
        print(run());
        Object.setPrototypeOf(o, proto);
    }
    print(run(), hits);
    owner.score = null;
    try { run(); } catch (e) { print(e.name); }
} else if (name === "callMethodExit") {
    function drive(o, p) {
        p.count++;
        return o.shift(p) + 0.5;
    }
    const o = {x: 1, shift(p) {
        if (p.x < 0) return p.x - this.x;
        return p.x + this.x;
    }};
    const p = {count: 0, x: 3}, run = drive.bind(null, o, p);
    print(run(), run(), run(), run());
    p.x = 2147483647;
    print(run(), p.count);
    p.x = -2;
    print(run(), p.count);
} else if (name === "callMethodArgExit") {
    // Exit between loading the method and calling it. The receiver and
    // the callable must both be restored, without replaying count++.
    function drive(o, x) {
        o.count++;
        return o.shift(x + 1);
    }
    const o = {count: 0, shift(x) { return this.count + x; }};
    print([1, 2, 3, 4, 5, 2147483647, 7].map(drive.bind(null, o)));
    print(o.count);
} else if (name === "callMethodLoop") {
    const o = {x: 1.25, score(p, i) {
        if (i & 1) return this.x + p.x;
        return this.x - p.x;
    }};
    print(methodLoop(o, o, 64), o.x);
} else if (name === "denseObjects") {
    function dot(a, b) { return a.x * b.x + a.y * b.y; }
    function sum(fn, values, b) {
        let s = 0.25;
        for (let i = 0; i < values.length; i++) s += fn(values[i], b);
        return s;
    }
    const a = {x: 3, y: 1}, b = {x: 1, y: 2}, values = new Array(64).fill(a);
    const run = sum.bind(null, dot, values, b);
    print(run());
    values[32] = {x: 5, y: 2};
    print(run());
    let hits = 0;
    values[24] = {get x() { hits++; return 1; }, y: 2};
    print(run(), hits);
    values[24] = a;
    values[17] = {y: 3, x: 5};
    print(run());
    values[17] = a;
    values[24] = {x: {valueOf() { hits++; return 4; }}, y: 1};
    print(run(), hits);
    values[24] = a;
    values[19] = null;
    try { run(); } catch (e) { print(e.name); }
    values[19] = a;
    print(run());
} else if (name === "densePending") {
    function add(a, b) { return b.y + a.x; }
    function sum(fn, values) {
        let s = 0.25;
        for (let i = 0; i < 64; i++) s += fn(values[i], values[i+1]);
        return s;
    }
    const values = new Array(65).fill({x: 1, y: 2});
    // A shape exit on the second load must restore the first object.
    let hits = 0;
    values[32] = {x: 3, get y() {
        hits++;
        values[31] = {x: 7, y: 4};
        return 5;
    }};
    print(sum(add, values), hits, values[31].x);
} else if (name === "mathIntrinsic") {
    function abs(x) { return Math.abs(x); }
    function min(x, y) { return Math.min(x, y); }
    function max(x, y) { return Math.max(x, y); }
    function nested(x, y) { return Math.min(Math.abs(x), Math.max(x, y)); }
    print(numbers([0.5, -0.5, -1.5, -0, 0, NaN, -Infinity, -2147483648].map(abs)));
    for (const fn of [min, max, nested])
        print(numbers([fn(1.5, 0.5), fn(2.5, 1.5), fn(3.5, 2.5),
                       fn(-0, -0), fn(-0, 0), fn(0, -0), fn(NaN, 2), fn(2, NaN),
                       fn(-Infinity, Infinity), fn(1.25, -3), fn(-2, 3.5)]));
} else if (name === "mathTarget") {
    function run(x) { return Math.abs(x) + 0.25; }
    const abs = Math.abs;
    print([-1.5, -2.5, -3.5, -4.5, -5.5].map(run));
    Math.abs = x => x * 2;
    print(run(-3.5));
    let hits = 0;
    Object.defineProperty(Math, "abs", {get() { hits++; return abs; }});
    print(run(-4.5), hits);
    Object.defineProperty(Math, "abs", {value: abs, writable: true});
    const original = Math;
    globalThis.Math = {abs(x) { return x - 1; }};
    print(run(-5.5));
    globalThis.Math = original;
    print(run(-6.5), hits);
} else if (name === "numberType") {
    function test(x) { return typeof x === "number" ? x + 0.25 : -1; }
    print([1.5, -1.5, 3.5, 4.5, -0, NaN, Infinity, null, "1", 2n, {}, 7].map(test));
} else if (name === "permutation") {
    function exchange(a, i, j) {
        const x = a[i];
        a[i] = a[j];
        a[j] = x;
    }
    function rotate(a, i, j, k) {
        const x = a[i];
        a[i] = a[j];
        a[j] = a[k];
        a[k] = x;
    }
    // Reading a destination after writing it cannot be a permutation.
    function copy(a, i, j) {
        a[i] = a[j];
        a[j] = a[i];
    }
    const obj = {key: 17}, a = [obj, "label", 12n];
    exchange(a, 0, 1); exchange(a, 0, 1); exchange(a, 0, 1); exchange(a, 0, 1);
    exchange(a, 1, 1);
    print(a[0] === obj, a[1], a[2] === 12n);
    rotate(a, 0, 1, 2); rotate(a, 0, 1, 2); rotate(a, 0, 1, 2); rotate(a, 0, 1, 2);
    print(a[0], a[1] === 12n, a[2] === obj);
    // i === k changes the value read by the second assignment. Exit
    // before the first store so the interpreter can execute in order.
    rotate(a, 0, 1, 0);
    print(a[0], a[1] === 12n, a[2] === obj);
    copy(a, 0, 2); copy(a, 0, 2); copy(a, 0, 2); copy(a, 1, 2);
    print(a[0] === obj, a[1] === obj, a[2] === obj, a[0].key);
    exchange(a, 3, 0);
    print(a.length, a[0], a[3] === obj);
} else if (name === "entryAlias") {
    const p = {x: 1}, q = {x: 2};
    print(entryAlias(p, q, 1), entryAlias(p, q, 2), entryAlias(p, q, 3),
          entryAlias(p, q, 4), entryAlias(q, q, 5), entryAlias(p, p, 6), p.x, q.x);
} else if (name === "entryAssign") {
    const p = {x: 1, y: 0};
    print(entryAssign(p, 0.5), entryAssign(p, 0.5), entryAssign(p, 0.5),
          entryAssign(p, 0.5), entryAssign(p, -0), Object.is(p.y, -0),
          entryAssign(p, NaN), p.y, entryAssign(p, -Infinity), p.x, p.y);
} else if (name === "entryStore") {
    storeEffects();
} else if (name === "storeLoop") {
    const p = {x: 1}, q = {x: 2};
    print(storeLoop(12, p, q), p.x, q.x);
    print(storeLoop(12, p, p), p.x);
} else if (name === "deadPhi") {
    print(deadPhi(6), deadPhi(64), deadPhi(65));
} else if (name === "pair") {
    print(pair(64, 0), pair(60000, 11));
} else if (name === "slots") {
    const f = permuted(scriptArgs[2]);
    print(f(2099, -391), f(2731, 67));
} else if (name === "sparse") {
    // Only locals 257 and 258 and argument 4 occur inside the loop.
    const unused = Array.from({length: 257}, (_, i) => "d" + i).join(",");
    const f = Function("a", "b", "c", "seed", "limit",
        "var " + unused + ", s=seed, i=2; while(i<limit){ s=s+i; i=i+1; } return s;");
    print(f(1, 2, 3, -7, 512));
} else if (name === "spills" || name === "floatSpill") {
    // The loop-carried rotation crosses the register/spill boundary.
    const float = name === "floatSpill";
    const vars = Array.from({length: float ? 18 : 16}, (_, i) => "v" + i);
    const init = vars.map((v, i) =>
        v + "=" + (float ? (["-0", "NaN"][i] || i + 0.125) : i)).join(",");
    const moves = vars.map((v, i) => v + "=" + (vars[i + 1] || "tmp")).join(";");
    const f = Function("n", `var ${init}, tmp=0, i=0;
        while (i<n) { tmp=v0; ${moves}; i++; } return [${vars}];`);
    print(numbers(f(101)));
} else if (name === "wide") {
    // Force if_false with a 32-bit operand and a 16-bit backedge.
    const f = Function("n", "var i=0,s=1;while(i<n){" +
        "s+=100000;".repeat(19) + "i++;}return s;");
    print(f(256));
} else if (name === "guards") {
    guards();
} else if (name === "typeRecovery") {
    print(sum(30, 0.5), sum(30, 1.5), sum(30, 2.5), sum(30, 5));
} else if (name === "widen") {
    print(sum(30, 5), sum(30, 0.5), sum(30, 1.5), sum(30, 2.5), sum(30, 9));
} else if (name === "widenMask") {
    function mask(x) {
        var s = 0;
        for (var i = 0; i < 40; i++) s += i & x;
        return s;
    }
    print(mask(5), mask(0.5), mask(1.5), mask(2.5), mask(9));
} else if (name === "widenXor") {
    function xorMask(x) {
        var s = 0;
        for (var i = 0; i < 40; i++) s += i & (x ^ 0);
        return s;
    }
    print(xorMask(5), xorMask(0.5), xorMask(1.5), xorMask(2.5), xorMask(9));
} else if (name === "failedWiden") {
    // Non-integral element keys still require a VM property lookup.
    function indexed(a, x) {
        var s = 0;
        for (var i = 0; i < 40; i++) s += a[x];
        return s;
    }
    const a = [1, 2, 3];
    print(indexed(a, 1), indexed(a, 0.5), indexed(a, 1.5), indexed(a, 2.5), indexed(a, 2));
} else if (name === "floatNeg") {
    const buf = new Float64Array(1);
    const bits64 = new BigUint64Array(buf.buffer);
    for (const x of [NaN, -NaN, -0, 0, -1.5, Infinity, -Infinity]) {
        buf[0] = negate(32, x);
        print(bits64[0].toString(16));
    }
} else if (name === "floatPhi") {
    print(floatPhi(5555, 0.375), floatPhi(11111, -0.25));
} else if (name === "mixedPhi") {
    print(mixedPhi(1001), mixedPhi(5120));
} else if (name === "floatCmp") {
    [0.125, 0.5, 0.875, NaN, -Infinity, Infinity, -0].forEach(x => print(floatCmp(32, x)));
} else if (name === "floatTruth") {
    print(floatTruth(32, 0.5), floatTruth(32, NaN), floatTruth(32, -0), floatTruth(32, -Infinity));
} else if (name === "floatScale" || name === "floatDiv") {
    [0.875, -0, 0, NaN, -Infinity, Infinity, -Number.MIN_VALUE].forEach(x => log(kernel, 20, x));
} else if (name === "dense") {
    const a = Array.from({length: 1024}, (_, i) => i);
    print(dense(a.length, a));
    a[21] = 1.25;
    print(dense(a.length, a));
    a[30] = NaN;
    print(dense(a.length, a));
} else if (name === "lengthSum") {
    const a = Array.from({length: 12001}, (_, i) => i & 1 ? i + 0.5 : i);
    print(lengthSum(0, a));
    a.length = 35;
    print(lengthSum(0, a));
} else if (name === "arrayOob") {
    const a = Array.from({length: 31}, (_, i) => i);
    print(dense(32, a));
} else if (name === "transform") {
    const a = Array.from({length: 12001}, (_, i) => (i & 7) + 0.5);
    print(transform(0, a), a[0], a[11999]);
    a[31] = "2";
    print(transform(0, a), a[30], a[31], a[32]);
} else if (name === "tdz") {
    function read(a) {
        let s = 0;
        for (let i = 0; i < a.length; i++) {
            const x = i === 13 ? x : a[i];
            s += x;
        }
        return s;
    }
    try {
        read(new Array(30).fill(1.25));
        throw Error("missing TDZ exception");
    } catch (e) {
        print(e.name);
    }
} else if (name === "arrayEffects") {
    arrayEffects();
} else if (name === "arraySources") {
    arraySources();
} else if (name === "arrayWrite") {
    const a = Array.from({length: 41}, () => 0);
    a[19] = "old";
    print(overwrite(40, a), a[0], a[19], a[40]);
} else if (name === "arrayCompound") {
    function update(a, b) {
        for (var i = 0; i < a.length; i++) {
            a[i] += i * 0.5;
            b[i] = i - 128;
        }
    }
    const a = new Array(40).fill(1), b = new Array(40).fill(0.25);
    update(a, b);
    print(a[19], a[39], b[19], b[39]);
} else if (name === "arrayCopy") {
    const a = Array.from({length: 40}, (_, i) => i & 1 ? i + 0.5 : i);
    const b = Array.from({length: 40}, () => 1);
    a[12] = -0;
    a[13] = NaN;
    a[14] = Infinity;
    a[21] = "copy";
    copy(40, a, b);
    if (!a.every((value, i) => Object.is(value, b[i]))) throw Error("copy mismatch");
    print(Object.is(b[12], -0), b[13], b[14], b[21], b[39]);
} else if (name === "arrayAlias") {
    const a = [1, 2.5, 3, 4, 5.25, 6, 7, 8];
    print(alias(101, a, a.slice()), numbers(a));
    print(alias(101, a, a), numbers(a));
} else if (name === "arrayFrozen") {
    const a = Array.from({length: 32}, () => 1);
    const frozen = Object.freeze(a.slice());
    print(delayedWrite(32, a));
    log(delayedWrite, 32, frozen);
    if (frozen[23] !== 1) throw Error("mutated frozen array");
} else if (name === "typedRead" || name === "typedWrite" || name === "typedCast") {
    typedViews(name, globalThis[scriptArgs[2] + "Array"]);
} else if (name === "typedLength") {
    typedLength();
} else if (name === "typedPrototype") {
    typedPrototype();
} else if (name === "typedResize") {
    typedResize();
} else if (name === "typedAlias") {
    typedAlias();
} else if (name === "typedFallback") {
    typedFallback();
} else if (name === "typedOob") {
    const a = new Float64Array(31).fill(1.5);
    print(arrayCheckpoint(32, a));
} else if (name === "typedNegative") {
    function reverse(a) {
        var s = 0.125;
        for (var i = a.length - 1; i >= -1; i--) s += a[i];
        return s;
    }
    print(reverse(new Int8Array(32).fill(-2)));
} else if (name === "typedWriteOob") {
    const a = new Float32Array(31);
    print(overwrite(40, a), a[0], a[30]);
    const buf = new Float32Array(41).fill(2).buffer.transferToImmutable();
    const immutable = new Float32Array(buf);
    print(overwrite(40, immutable), immutable[0], immutable[19]);
} else if (name === "typedFloat") {
    const a = Float64Array.from({length: 40}, (_, i) => i + 1 / 3);
    a.set([-0, NaN, Infinity, -Infinity, 1e-50, -1e-50, 1e50], 13);
    const b = new Float32Array(a.length);
    copy(a.length, a, b);
    if (!b.every((x, i) => Object.is(x, Math.fround(a[i])))) throw Error("float cast");
    print(numbers(Array.from(b.subarray(13, 20))));
} else if (name === "typedClamped") {
    const a = new Float64Array([1, 2, 3, 4, 0.5, 1.5, 2.5, 3.5, 126.5, 127.5, 128.5,
        253.5, 254.5, 255.5, 0.49999999999999994, 0.5000000000000001,
        -1, 256, -0, NaN, -Infinity, Infinity]);
    const b = new Uint8ClampedArray(a.length);
    copy(a.length, a, b);
    print(numbers(Array.from(b)));
} else if (name === "typedHigh") {
    const a = new Uint32Array([1, 2, 3, 4, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff]);
    const b = new Float64Array(a.length);
    copy(a.length, a, b);
    print(numbers(Array.from(b)));
} else if (name === "typedNonfinite") {
    function reciprocal(n, a) {
        for (var i = 0; i < n; i++) a[i] = 1 / (i - 21);
    }
    const a = new Int16Array(32).fill(4);
    reciprocal(32, a);
    print(numbers(Array.from(a)));
} else if (name === "typedDetached") {
    const a = new Uint32Array(32).fill(42);
    print(dense(32, a));
    a.buffer.transfer();
    print(dense(32, a));
} else if (name === "typedKinds") {
    const a = new Int16Array(64).fill(-1);
    print(typedRead(0, a), typedRead(0, new Uint16Array(a.buffer)));
    print(typedRead(0, new Uint8Array(a.buffer)), typedRead(0, a));
} else if (name === "shapeChanges") {
    shapeChanges();
} else if (name === "shapeEffects") {
    shapeEffects();
} else if (name === "shapeValues") {
    shapeValues();
} else if (name === "shapeLength") {
    const obj = {value: 22, length: 4};
    print(objectLength(32, obj));
    obj.length = 0.5;
    print(objectLength(32, obj));
} else if (name === "shapeLayout") {
    // The old offset still contains a Number in every layout.
    print(propertySum(32, {a: 0, value: 1, b: 2}));
    print(propertySum(32, {value: 3, a: 4, b: 5}));
    print(propertySum(32, {b: 6, a: 7, value: 8}));
    print(propertySum(32, {a: 9, value: 10, b: 11}));
} else if (name === "point") {
    const p = {x: 2.5, unused: "x", y: 0.125};
    print(point(32, p));
    p.y = -3;
    print(point(32, p));
} else if (name === "shapeFallback") {
    log(propertySum, 32, Object.create({value: 2}));
    log(propertySum, 32, {get value() { return 0.5; }});
    log(propertySum, 32, new Proxy({value: 3}, {}));
} else if (name === "limits") {
    // A long backedge or too many live slots must not partially compile.
    const vars = Array.from({length: 63}, (_, i) => "v" + i); // plus i and n
    const init = vars.map((v, i) => v + "=" + i).join(",");
    const body = vars.map(v => v + "+=i;").join("");
    const wide = Function("n", "var i=0,s=0;while(i<n){" +
        "s+=100000;".repeat(170) + "i++;}return s;");
    const many = Function("n", "var " + init + ",i=0;while(i<n){" +
        body + "i++;}return v24;");
    print(wide(10), many(10));
} else if (name === "fallback") {
    let calls = 0;
    log(effects, 100, { get value() {
        if (++calls === 29) throw Error("getter");
        return calls;
    }});
    if (calls !== 29) throw Error("replayed getter");
    // A captured write must stay observable and exclude native fusion.
    log(call, 100, i => { calls++; return i & 7; });
    if (calls !== 129) throw Error("lost callback side effects");
} else if (name === "exitMul") {
    log(multiply, 20, 5);
    log(multiply, 9, -1); // Negative zero.
} else if (name === "exitUnsigned") {
    print(unsigned(17, 7), unsigned(17, -1));
} else if (name.startsWith("exit")) {
    const [fn, seed] = {
        exitAdd: [sum, 2147483261],
        exitSub: [countdown, -2147480000],
        exitInc: [inc, 2147483631],
        exitDec: [dec, -2147483632],
        exitDeep: [deep, 2147483261],
    }[name];
    print(fn(128, 11), fn(128, seed), fn(128, 11));
} else {
    print(kernel(4096, -71));
    [-3, 0, 1, 3, 4, 5, 31, 32, 33, 4999, 5000, 5001, 65535, 65536, 65537]
        .forEach(n => print(kernel(n, 0)));
}
