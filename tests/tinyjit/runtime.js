// Exercise values that escape via a return, a side exit or a tail call.
function check(ok) { if (!ok) throw Error("runtime result"); }
function record(x, y, obj) {
    return { x: x + 2, y: y / 2, obj, old: obj.value, valid: x < y, x: x - 1 };
}
function scalar(x, y) {
    const p = {x: x + y, y: x - y};
    return p.x * p.y;
}
function alias(x, y) {
    const p = {x, y};
    const q = p;
    if (x < 0) { q.y++; return p === q && p.y === y + 1; }
    return p.x + q.y;
}
function update(obj, x) {
    const p = {old: obj.value, next: x + 1};
    obj.value = x;
    return p;
}
function clip(s, i, j) { return s.slice(i, j); }
function tail(s, start) { return s.slice(start); }
function width(s, i, j) { const t = s.slice(i, j); return t.length; }
function relay(fn, n) { return fn({v: n + 1}); }
function relayMethod(o, s) { return o.take(s.slice(1, -1)); }
function bounce(p) {
    if (p.v < 0) throw new RangeError("bad input");
    if (p.v === 7) return relay(bounce, 0);
    return p.v * 3;
}
const saved = String.prototype.slice;
const host = {take(s) { this.calls++; return s + "!"; }, calls: 0};
const obj = {value: 8};
let previous, total = 0;
for (let i = 0; i < 128; i++) {
    const v = record(i, -0, obj);
    check(v !== previous && v.obj === obj && v.x === i-1 && Object.is(v.y, -0));
    check(Object.keys(v).join(",") === "x,y,obj,old,valid");
    check(!v.valid && v.old === obj.value);
    previous = v;
    const old = obj.value;
    const pair = update(obj, i);
    check(pair.old === old && pair.next === i + 1 && obj.value === i);
    check(scalar(i, 3) === i*i - 9 && alias(i, 7) === i + 7);
    check(relay(bounce, i) === (i === 6 ? 3 : (i+1)*3));
    check(relayMethod(host, "xyz") === "y!");
    total += width("abcdefgh", i - 4, i);
}
check(alias(-1, 10) === true && host.calls === 128);
check(record(2147483647, 2, obj).x === 2147483646);
check(update(obj, 2147483647).next === 2147483648);
check(scalar(50000, 9) === 2499999919);
let threw = false;
try { relay(bounce, -2); } catch (e) { threw = e instanceof RangeError; }
check(threw && relay(bounce, 2) === 9);
// Warm the direct substring path with integer bounds independently of
// runtime callbacks. Keep the boundary and replacement probes below.
const longText = "a\u4e2d\ud800\udc00bc".repeat(96);
for (let i = 0; i < 192; i++) {
    const offset = i - 64, end = offset + ((i * 3) & 63);
    check(clip(longText, offset, end) === saved.call(longText, offset, end));
}
let hits = 0;
try {
    String.prototype.slice = function() { hits++; return "replaced"; };
    check(clip("abc", 0, 2) === "replaced");
    Object.defineProperty(String.prototype, "slice", {get() { hits++; return saved; }});
    check(clip("abc", 0, 2) === "ab");
} finally {
    Object.defineProperty(String.prototype, "slice",
        {value: saved, writable: true, configurable: true});
}
check(hits === 2 && clip("abc", 1, 3) === "bc");
const indices = [-2147483648, -17, -5, -1, 0, 2, 4, 8, 65537, 2147483647];
for (const s of ["abcdef", "", "a\u4e2d\ud800\udc00b", "0123456789".repeat(110).slice(7, 817)]) {
    for (const i of indices) {
        check(tail(s, i) === saved.call(s, i));
        for (const j of indices) {
            const expected = saved.call(s, i, j);
            check(clip(s, i, j) === expected && width(s, i, j) === expected.length);
            total += expected.length;
        }
    }
}
print("runtime checks passed", total);
