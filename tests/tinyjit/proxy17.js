// Proxy invariant checks must see the descriptor *after* the user trap.
"use strict";

function check(value) {
    if (!value) throw Error("proxy invariant");
}
function throwsType(f) {
    try { f(); } catch (e) {
        if (e instanceof TypeError) return;
        throw e;
    }
    throw Error("expected TypeError");
}

const token = Symbol("probe");
const marker = {};
const handler = { get() { return marker; }, set() { return true; } };
for (const key of ["x", token, 0]) {
    for (const configurable of [false, true]) {
        for (const writable of [false, true]) {
            const target = Object.create(null);
            Object.defineProperty(target, key, {value: 42, configurable, writable});
            const p = new Proxy(target, handler);
            if (configurable || writable) {
                check(p[key] === marker && Reflect.set(p, key, marker));
                check(target[key] === 42);
            } else {
                throwsType(() => p[key]);
                throwsType(() => Reflect.set(p, key, marker));
                check(Reflect.set(p, key, 42));
            }
        }
    }
}
const fixed = Object.freeze({zero: -0, nan: NaN, obj: marker});
const mirrored = new Proxy(fixed, {get(t, k) { return t[k]; }, set() { return true; }});
check(Object.is(mirrored.zero, -0) && Number.isNaN(mirrored.nan));
check(mirrored.obj === marker && Reflect.set(mirrored, "obj", marker));
check(Reflect.set(mirrored, "nan", NaN));
throwsType(() => Reflect.set(mirrored, "zero", 0));
throwsType(() => new Proxy(fixed, {get() { return 0; }}).zero);

let calls = 0;
const target = Object.create({get absent() { throw Error("prototype lookup"); }});
const proxy = new Proxy(target, {
    get(t, k) {
        calls++;
        if (calls === 2049) Object.defineProperty(t, k, {value: 0, writable: false, configurable: false});
        return marker;
    },
    set(t, k, v) {
        calls++;
        if (calls === 2050) Object.defineProperty(t, k, {set: undefined, configurable: false});
        return true;
    }
});
for (let i = 0; i < 1024; i++) {
    target.x = i;
    check(proxy.x === marker && Reflect.set(proxy, "absent", i));
}
throwsType(() => proxy.x);
throwsType(() => Reflect.set(proxy, "absent", marker));
check(calls === 2050);
const inherited = new Proxy(Object.create(fixed), handler);
check(inherited.obj === marker && Reflect.set(inherited, "obj", 123));

let observed = 0;
const accessors = {};
Object.defineProperties(accessors, {
    read: {get() { throw Error("getter invoked"); }},
    write: {set(v) { throw Error("setter invoked"); }},
    both: {configurable: true, get: undefined, set: undefined}
});
const p = new Proxy(accessors, handler);
check(p.read === marker && Reflect.set(p, "write", 123));
throwsType(() => p.write);
throwsType(() => Reflect.set(p, "read", 123));
check(p.both === marker && Reflect.set(p, "both", marker));
const nested = new Proxy(new Proxy({}, {
    getOwnPropertyDescriptor(t, k) { observed++; return undefined; }
}), handler);
check(nested.x === marker && Reflect.set(nested, "x", 123) && observed === 2);
const refuses = new Proxy({}, {set() { return false; }});
check(!Reflect.set(refuses, "x", 1));
throwsType(() => { refuses.x = 1; });
const revocable = Proxy.revocable({}, handler);
revocable.revoke();
throwsType(() => revocable.proxy.x);
throwsType(() => Reflect.set(revocable.proxy, "x", 1));
for (const value of [[], new Uint16Array(3)]) {
    const wrapped = new Proxy(value, handler);
    check(wrapped[0] === marker && Reflect.set(wrapped, "0", 1));
}
print("proxy checks passed", calls, observed);
