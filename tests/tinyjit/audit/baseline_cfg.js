"use strict";

let effects = [];
function record(event) { effects.push(event); }
function read(obj, key, n) {
    let item;
    if (n < 0) {
        item = obj[key];
        obj.next = item;
    } else if (n === 0) {
        item = obj.next;
    } else {
        item = obj[key];
    }
    if (!item || item.value === undefined)
        return item;
    return item.value + n;
}
function run(obj, key, count) {
    let sum = 0;
    for (let i = 0; i < count; ++i) {
        if (i < 3) continue;
        if (i >= 1100) break;
        let v = read(obj, key, i - 5);
        if (v === 0) continue;
        if (v === 44) sum = sum - v;
        else sum = sum + v;
    }
    return sum;
}
const obj = {
    k: {value: 3}, next: {value:0}
};
const proxy = new Proxy(obj, {
    get(o,k,receiver) { record('g:'+k); return Reflect.get(o,k,receiver); },
    set(o,k,v,receiver) { record('s:'+k); return Reflect.set(o,k,v,receiver); },
});
print(run(proxy,'k',2100),effects.length,effects.slice(0,12));
function thrown(o,k,n) {
    try {
        switch(n) {
        case 1: return read(o,k,-1);
        case 2: return read(o,k,0);
        default: return read(o,k,n);
        }
    } catch (e) {
        print(e.name,e.message);
    } finally {record('finally')}
}
for (let i=0;i<1200;i++) thrown(proxy,'k',i%3);
const bad={ [Symbol.toPrimitive](){ record('key');throw new TypeError('key'); } };
const blocked={get k(){record('getter');return {value:1}},
               set next(v){record('setter');throw new RangeError('setter')}};
print(thrown(proxy,bad,1),thrown(blocked,'k',1),effects.slice(-7));
function math(a,b,k) {
    if (k===0) return a+b;
    if (k===1) return a-b;
    if (k===2) return a<=b;
    return a!==b;
}
let sum=0;
for(let i=0;i<1300;i++)sum+=math(i,3,i%2);
print(sum,math(-0,0,1),Object.is(math(-0,0,1),-0),math(2147483647,3,0),
      math(2147483647,-3,1),math(1n,2n,0),math('7',3,0),math(NaN,1,2),math(NaN,NaN,3));

function formatter(useFloat) {
    return (key,i) => key+"="+(useFloat ? (["-0","NaN"][i] || i+0.125) : i);
}
let format=formatter(true);
for (let i=0;i<1300;i++) {
    const result=format('v'+i,i);
    if (i<12 || i>1293) print(result);
}
