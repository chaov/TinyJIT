// Compare escaping, aliased and fully scalarized arguments at identical call sites.
function check(v) { if (!v) throw Error("escape or ownership mismatch"); }
function select(p) { return p.above ? p.x + p.y : p.y - p.x; }
function choose(fn, x) { return fn({x, y:x + 2, above:x > 4}); }
function aliased(fn, x) {
    const p = {x, y:x + 2, above:x > 4};
    const q = p;
    return fn(p) + q.y;
}
function sliceSize(t) { return t.length + 2; }
function range(fn, text, a, b) { return fn(text.slice(a, b)); }
function offset(p) { return p.x + p.y; }
function scan(fn, n) {
    let sum = 0;
    for (let i=0; i<n; i++) sum += fn({x:i & 15, y:i & 3});
    return sum;
}
function change(p) { p.y += 10; return p.y; }
let saved;
function hold(p) { saved = p; return p.x; }
for (let i=0; i<256; i++) {
    const v = i > 4 ? i+i+2 : 2;
    check(choose(select, i) === v && aliased(select, i) === v+i+2);
    check(range(sliceSize, "a\u1234\ud800\udc00b", i%5, 5) === 7-i%5);
}
check(choose(select, 1073741823) === 2147483648);
check(aliased(change, 4) === 32);
check(choose(hold, 42) === 42 && saved.x === 42);
check(choose(select, 7) === 16);
check(range(t => t, "abcd", 1, 3) === "bc");
check(scan(offset, 131072) === 1179648);
check(scan(hold, 256) === 1920 && saved.x === 15 && saved.y === 3);
let thrown = 0;
try { choose(p => { throw p; }, 5); } catch (p) { thrown = p.x; }
check(thrown === 5 && choose(select, -1) === 2);
function label(o, s, x) { o.name = s; o.n = x + 1; return o; }
function after(o, s, other) { o.name = s; return other.name; }
function conditional(o, s, n) { if (n < 0) return o; o.name = s; return o; }
function compare(o, s) { return o.name === s; }
function defaulted(p, flag) { if (flag) return p.x; return p.x * 2; }
let o = {name:"begin", n:1};
for (let i = 0; i < 256; i++) {
    const text = "name" + i;
    check(label(o, text, i) === o && o.name === text && o.n === i + 1);
    check(compare(o, text) && !compare(o, "wrong-length"));
    check(compare(o, ("-" + text).slice(1)) && !compare(o, "xxxx" + i));
    check(after(o, "a", o) === "a");
    check(conditional(o, "b", -1) === o && o.name === "a");
    check(conditional(o, text, i) === o && o.name === text);
    check(defaulted({x:i}) === i * 2);
    if (!(i & 15)) gc();
}
check(defaulted({x:7}, true) === 7);
check(label(o, "wide", 2147483647).n === 2147483648 && o.name === "wide");
let calls = 0;
Object.defineProperty(o, "name", {set(s) { calls++; saved = s; }});
label(o, "assigned", 12);
check(calls === 1 && saved === "assigned" && o.n === 13);
const frozen = Object.freeze({name:"immutable", n:0});
let rejected = false;
try { label(frozen, "ignored", 9); } catch (e) { rejected = e instanceof TypeError; }
check(rejected);
check(frozen.name === "immutable" && frozen.n === 0);
print("escape checks passed", calls, thrown, o.n);
