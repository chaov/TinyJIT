// Run with --jit-threshold=4. A successful earlier guard proves that the
// same index is valid, but it says nothing about the current payload.
function check(actual, expected) {
    if (!Object.is(actual, expected))
        throw new Error("got " + actual + ", expected " + expected);
}

function dense(a, b, i, value) {
    const old = a[i];
    b[i] = value;
    return old + a[i];
}

function views(a, b, i, value) {
    const old = a[i];
    b[i] = value;
    return old + a[i];
}

function writeAfterRead(a, i, value) {
    const old = a[i];
    a[i] = value;
    return old + a[i];
}

function loads(a, b, i) {
    return a[i] + b[i] + a[i];
}

function chars(s, i) {
    return s.charCodeAt(i) + s.charCodeAt(i);
}

// Skipping the first read must leave the later guard intact.
function choose(a, i, first) {
    if (first) a[i];
    return a[i];
}

function chooseChar(s, i, first) {
    if (first) s.charCodeAt(i);
    return s.charCodeAt(i);
}

// With aliasing, bias changes on every iteration. The scale and array
// length stay fixed within this invocation but may change on the next.
function accumulate(p, q, a) {
    let sum = 0.25;
    for (let i = 0; i < a.length; i++) {
        sum += a[i] * p.scale + p.bias;
        q.bias += 1;
    }
    return sum;
}

const input = [1, 2, 3, 4];
const bytes = new Uint8Array(4);
const alias = new Uint8Array(bytes.buffer);
for (let n = 0; n < 64; n++) {
    const a = [2, 3], b = [4, 5];
    const shared = (n & 1) === 0;
    check(dense(a, shared ? a : b, 1, 1.5), shared ? 4.5 : 6);
    check(loads(a, b, 0), 8);
    bytes[2] = 7;
    check(views(bytes, alias, 2, 267), 18);
    check(writeAfterRead(bytes, 2, 1.25), 12);
    check(chars("abc", 1), 196);
    check(choose(a, 0, shared), 2);
    check(chooseChar("xy", 1, shared), 121);
    const p = {scale: 2, bias: 3}, q = {scale: 2, bias: 3};
    check(accumulate(p, shared ? p : q, input), shared ? 38.25 : 32.25);
}
// A reused bounds check cannot suppress the typed store conversion exit.
check(writeAfterRead(bytes, 2, Infinity), 1);
check(bytes[2], 0);
check(loads(input, [], 0), NaN);
check(choose([1, 2, "text"], 2, false), "text");
check(choose(input, -1, false), undefined);
check(chooseChar("xy", 2, false), NaN);
check(chars("a\u4e2d", 1), 0x4e2d * 2);
check(chars("a", -1), NaN);
check(accumulate({scale: 3, bias: 1}, {scale: 2, bias: 0}, [5, 4, 3]), 39.25);
print("optimizer checks passed");
