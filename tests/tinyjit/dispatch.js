/* Fused short-circuit branches must return the original operand, even
   across a collection. Test both taken and fallthrough control flow. */
function check(v) {
    if (!v) throw Error("dispatch mismatch");
}
let calls = 0;
const marker = { valueOf() { throw Error("unexpected conversion"); } };
const right = () => { calls++; return marker; };
function and(x) { return x && right(); }
function or(x) { return x || right(); }
function nest(x, y) { return (x && y) || right(); }
function branches(x) {
    let first, second, third;
    if (x) {
        let a = x, b = a, c = b;
        first = c;
    } else {
        let a = x, b = a, c = b;
        second = c;
    }
    try { let a = b, b = 1; }
    catch (e) { third = e instanceof ReferenceError; }
    return third && Object.is(first === undefined ? second : first, x);
}
const values = [null, undefined, false, true, -1, 0, -0, 3.5, NaN, Infinity, "", "abc",
                Symbol("x"), 0n, 1n, 1n << 125n, -1n << 128n, marker, [], () => 2];
let expected = 0;
for (let i = 0; i < 10000; ++i) {
    let x = values[i % values.length], y = values[(i * 11 + 5) % values.length];
    let truth = Boolean(x);
    check(Object.is(and(x), truth ? marker : x));
    check(Object.is(or(x), truth ? x : marker));
    expected++;
    let both = truth ? Boolean(y) : false;
    check(Object.is(nest(x, y), both ? y : marker));
    expected += both ? 0 : 1;
    if (!(i % 37)) check(branches(x));
}
check(calls === expected);
const keys = ["0", "-0", "01", "2147483647", "2147483648", "4294967295", "hello",
              "k\u0000y", "\u4e2d\u6587", "", "constructor", Symbol("key")];
let reads = 0;
const convert = {[Symbol.toPrimitive]() { ++reads; return "hello"; }};
function read(o, k) { return o[k]; }
const target = Object.create(null);
for (let i = 0; i < keys.length; i++) target[keys[i]] = i;
const proxy = new Proxy(target, {
    get(t, k, receiver) { check(receiver === proxy); return Reflect.get(t, k, receiver); }
});
for (let i = 0; i < 5000; i++) {
    let j = i % keys.length;
    let o = i % 3 ? proxy : target;
    check(read(o, keys[j]) === j);
    check(read(o, convert) === 6);
}
check(reads === 5000);
print("dispatch checks passed", calls, reads);
