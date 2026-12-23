/* All these call targets and prototype links may change between entries. */
let own = Object.prototype.hasOwnProperty;
function borrowed(o, k) { return own.call(o, k); }
function chained(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }
function method(o, k) { return o.hasOwnProperty(k); }
function direct(o, k) { return Object.hasOwn(o, k); }
function inherited(o, k) { return k in o; }
function combined(o, k, n) {
    let count = 0;
    for (let i = 0; i < n; i++) {
        if (k in o) count++;
        if (own.call(o, k)) count++;
    }
    return count;
}
function check(a, b) {
    if (a !== b) throw Error('expected ' + b + ', got ' + a);
}
const proto = { inherited: true };
const obj = Object.create(proto);
obj.x = 1;
for (let i = 0; i < 20000; i++) {
    let key = i & 1 ? 'x' : 'missing';
    let expected = !!(i & 1);
    check(borrowed(obj, key), expected);
    check(chained(obj, key), expected);
    check(method(obj, key), expected);
    check(direct(obj, key), expected);
    check(inherited(obj, key), expected);
}
check(combined(obj, 'inherited', 20000), 20000);
check(combined(obj, 'x', 20000), 40000);
check(combined(obj, 'missing', 20000), 0);
delete obj.x;
check(borrowed(obj, 'x'), false);
Object.setPrototypeOf(obj, { x: 3 });
check(inherited(obj, 'x'), true);
check(direct(obj, 'x'), false);
Object.defineProperty(obj, 'x', { get() { throw Error('getter ran'); } });
for (const test of [borrowed, chained, method, direct, inherited]) {
    check(test(obj, 'x'), true);
    for (let key of ['0', '01', '4294967295', '-0', '', '中文', 'a\0b', '__proto__']) {
        const other = { [key]: 1 };
        check(test(other, key.split('').join('')), true);
        check(test(other, key + '!'), false);
    }
    let key = Symbol('key');
    check(test({[key]: true}, key), true);
    let conversions = 0;
    check(test(obj, { toString() { conversions++; return 'x'; } }), true);
    check(conversions, 1);
}
const descriptor = Object.getOwnPropertyDescriptor(Object, 'hasOwn');
Object.hasOwn = () => 19;
check(direct(obj, 'x'), 19);
Object.defineProperty(Object, 'hasOwn', descriptor);
own.call = () => 23;
check(borrowed(obj, 'x'), 23);
check(chained(obj, 'x'), 23);
delete own.call;
const saved = own;
own = () => 31;
check(borrowed(obj, 'x'), 31);
own = saved;
const shadow = { hasOwnProperty: saved, prop: true };
check(method(shadow, 'prop'), true);
shadow.hasOwnProperty = () => 37;
check(method(shadow, 'prop'), 37);
let getters = 0;
Object.defineProperty(shadow, 'hasOwnProperty', {
    get() { getters++; return saved; }
});
check(method(shadow, 'prop'), true);
check(getters, 1);

let descTraps = 0, hasTraps = 0;
const proxy = new Proxy({ x: 1 }, {
    getOwnPropertyDescriptor() { descTraps++; return undefined; },
    has() { hasTraps++; return false; }
});
for (let test of [borrowed, chained, method, direct])
    check(test(proxy, 'x'), false);
check(descTraps, 4);
check(inherited(proxy, 'x'), false);
check(inherited(Object.create(proxy), 'not-an-atom-' + 123456), false);
check(hasTraps, 2);
const revoked = Proxy.revocable({}, {});
revoked.revoke();
for (const test of [borrowed, chained, method, direct, inherited]) {
    let threw = false;
    try { test(revoked.proxy, 'x'); } catch (e) { threw = e instanceof TypeError; }
    check(threw, true);
}
/* A missing proxy trap permits delegation for this operation only.
   Keep the original object for interrupts, exits and all ordinary reads. */
const handler = {};
const delegated = new Proxy({ key: 1 }, handler);
function fromProxy(o, k) { return own.call(o, k); }
function readAlso(o, k) { return own.call(o, k) ? o.x : 0; }
function methodAlso(o, k) { return o.hasOwnProperty(k); }
for (let i = 0; i < 30000; i++) {
    check(fromProxy(delegated, 'key'), true);
    check(borrowed(i & 1 ? delegated : obj, 'key'), !!(i & 1));
    check(readAlso({ x: 2 }, 'x'), 2);
    check(methodAlso({ x: 2 }, 'x'), true);
}
handler.get = (_, k) => k === 'hasOwnProperty' ? () => 95 : 81;
check(readAlso(delegated, 'key'), 81);
check(methodAlso(delegated, 'key'), 95);
handler.getOwnPropertyDescriptor = () => undefined;
check(fromProxy(delegated, 'key'), false);
delete handler.getOwnPropertyDescriptor;
const parent = { get getOwnPropertyDescriptor() { getters++; return undefined; } };
Object.setPrototypeOf(handler, parent);
check(fromProxy(delegated, 'key'), true);
check(getters, 2);
handler.has = () => { throw 57; };
let caught;
try { inherited(delegated, 'key'); } catch (e) { caught = e; }
check(caught, 57);
print('property presence checks passed');
