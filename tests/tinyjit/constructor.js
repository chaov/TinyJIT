// A reused Function program still creates a new function in the global realm.
"use strict";

function check(ok, label) {
    if (!ok) throw Error(label);
}
function throws(make, type) {
    try { make(); } catch (e) {
        if (e instanceof type) return;
        throw e;
    }
    throw Error("expected " + type.name);
}

const body = "return [anonymous, () => ++n, this, new.target]";
const first = Function("n", body);
const counter = first(10)[1];
first.prototype.flag = true;
first.extra = 123;
Object.freeze(first);
for (let i = 0; i < 128; i++) {
    const fn = new Function("n", body);
    check(fn !== first && fn.toString() === first.toString(), "function identity");
    check(fn.name === "anonymous" && fn.length === 1 && Object.isExtensible(fn), "metadata");
    check(!("extra" in fn) && !("flag" in fn.prototype) &&
          fn.prototype.constructor === fn, "prototype leaked");
    const [self, inc, receiver] = fn(i);
    check(self === fn && receiver === globalThis && new fn(i)[3] === fn, "bindings");
    check(inc() === i + 1 && counter() === i + 11 && inc() === i + 2, "capture");
}

let order = "";
const param = {toString() { order += "p"; return "x"; }};
const text = {toString() { order += "b"; return "return x"; }};
for (let i = 0; i < 3; i++) {
    check(Function(param, text)(i) === i, "string conversion");
    throws(() => Function("x", "return ("), SyntaxError);
    throws(() => Function("x", "x", "'use strict'; return x"), SyntaxError);
    throws(() => Function("x", Symbol()), TypeError);
}
check(order === "pbpbpb", "conversion order");
check(Function() !== Function() && Function()() === undefined, "empty body");

// The prototype must come from the current newTarget, including its traps.
class Derived extends Function {}
const derived = new Derived("n", body);
check(derived instanceof Derived && derived(0)[0] === derived, "subclass");
function Target() {}
const make = () => Reflect.construct(Function, ["n", body], Target);
const before = make();
Target.prototype = {updated: true};
check(Object.getPrototypeOf(before) !== Target.prototype &&
      Object.getPrototypeOf(make()) === Target.prototype, "newTarget prototype");
const throwing = new Proxy(Target, {get() { throw RangeError(); }});
throws(() => Reflect.construct(Function, ["n", body], throwing), RangeError);
check(Object.getPrototypeOf(Function("n", body)) === Function.prototype, "after trap");

// Tagged template arrays belong to a particular parse, even in nested code.
const id = x => x;
for (const src of ["return tag`hi`", "return (() => tag`hi`)()"]) {
    const a = Function("tag", src), b = Function("tag", src);
    const tpl = a(id);
    check(tpl === a(id) && tpl !== b(id) && tpl.raw !== b(id).raw, "template site");
}

const Generator = (function*() {}).constructor;
const Async = (async function() {}).constructor;
const AsyncGenerator = (async function*() {}).constructor;
for (let i = 0; i < 8; i++) {
    const src = "return n";
    const gen = Generator("n", src), asyncGen = AsyncGenerator("n", src);
    check(gen(i).next().value === i && asyncGen(i).next() instanceof Promise, "generator");
    check(Async("n", src)(i) instanceof Promise && Function("n", src)(i) === i, "async");
    throws(() => Function("yield 1"), SyntaxError);
    check(Generator("yield 1")().next().value === 1, "generator syntax");
}

// Evict programs while retaining some of their closures.
const retained = [];
for (let i = 0; i < 256; i++) {
    const fn = Function("x", "return x + " + i);
    check(fn(2) === i + 2, "source mismatch");
    if (!(i % 16)) retained.push(fn);
}
for (let i = 0; i < retained.length; i++)
    check(retained[i](3) === 16 * i + 3, "eviction");
check(counter() === 139, "closure after eviction");
print("Function constructor checks passed");
