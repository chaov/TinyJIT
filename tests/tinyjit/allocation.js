// An escaped literal's layout can be shared, but its identity and values cannot.
function verify(ok) { if (!ok) throw Error("literal layout"); }
function point(x, obj) { return {x, obj, y: x + 1, positive: x > 0}; }
function repeated(x) { return {x, 2: x, y: x + 2, x: x + 1}; }
function consume(f, x) { return f({x, y: x + 1}); }
const original = Object.prototype;
const ref = {v: 2};
let last, saved, setterCalls = 0;
function read(p) {
    verify(last !== p && p.y === p.x + 1);
    last = Object.freeze(p);
    return p.x;
}
try {
    Object.defineProperty(original, "x", {
        configurable: true, set(v) { setterCalls++; }
    });
    for (let i = 0; i < 128; i++) {
        const p = point(i, ref);
        const d = Object.getOwnPropertyDescriptor(p, "x");
        verify(d.value === i && d.writable && d.enumerable && d.configurable);
        verify(p.obj === ref && p.y === i + 1 && p.positive === (i > 0));
        verify(Object.getPrototypeOf(p) === original && Object.keys(p).join() === "x,obj,y,positive");
        const pair = repeated(i);
        verify(Object.keys(pair).join() === "2,x,y" && pair.x === i + 1 && pair[2] === i);
        verify(consume(read, i) === i);
        if (i === 8) saved = p;
        else if (i & 1) Object.setPrototypeOf(p, null);
        else if (i & 2) delete p.obj;
        else Object.defineProperty(p, "x", {get() { return 99; }});
        if (!(i & 15)) gc();
    }
} finally {
    delete original.x;
}
verify(!setterCalls && saved.x === 8 && saved.obj === ref);
verify(point(2147483647, ref).y === 2147483648);
verify(point(30, ref).y === 31);
print("literal layout checks passed");
