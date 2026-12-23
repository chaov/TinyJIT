"""Check real call commits against upstream, including VM-visible side effects."""
from pathlib import Path
from random import Random
import hashlib
import json
import subprocess
import sys

stock, candidate, output = map(Path, sys.argv[1:])
output.mkdir(parents=True, exist_ok=True)
if not __debug__:
    raise SystemExit('assertions required')


def digest(s):
    return hashlib.sha256(s).hexdigest()


driver = """
let calls=0, events=[];
function loop(f,x,n) {
    let sum=0;
    for(let i=0;i<n;i++) sum += f(i,x);
    return sum;
}
"""
cases = {
    'reenter': driver + """
function update(i,o){
    calls++;
    if(i===1901 && !o.inner) events.push(loop(update,{inner:true},512));
    if(i%113===0) { o['k'+i]=i; events.push(i); }
    if(i%193===0) { const cycle={}; cycle.x=cycle; }
    return i & 7;
}
const obj={}; print(loop(update,obj,6000),calls,JSON.stringify(events),JSON.stringify(obj));
""",
    'throw': driver + """
function fail(i,o) {
    calls++;
    if(i===4001) {o.last=i; throw new Error("origin")}
    return i+0.25;
}
let x={}; try { loop(fail,x,6000) } catch(e){print(e.stack, x.last, calls)}
print(loop(fail,x,3600),calls);
""",
    'binding': """
let count=0, other=0;
var step=function(i){ if (++count===1025) step=function(j){ other++; return j*3 };return i; };
function run(n){let s=0; for(let i=0;i<n;i++) s+=step(i); return s}
print(run(7000), count, other);
""",
    'get': """
let calls=0, reads=0;
globalThis.next=function(i){
    calls++;
    if(i===1650) Object.defineProperty(globalThis,"next",{get(){reads++;return replacement}});
    return i&31;
}
function replacement(i){return -i}
function run(n){let s=0;for(let i=0;i<n;i++)s+=next(i);return s}
print(run(8000),calls,reads);
""",
    'discard': """
let sum=0;
function touch(x) { sum+=x; if (x===4096) return {x}; }
function run(f,n){for(let i=0;i<n;i++)f(i)}
run(touch,8192);print(sum)
""",
    'roots': """
let calls=0;
function outer(x){calls++;return x+1}
function inner(i){calls++;if(i===1731)return {valueOf(){calls++;return 43}};return i}
function run(f,g,n){let sum=0;for(let i=0;i<n;i++)sum+=f(g(i));return sum}
print(run(outer,inner,7011),calls);
""",
    'numbers': driver + """
let special; function edge(i,x){calls++;if (i===1500) return special;return i&1}
for (let x of [0,-0,NaN,Infinity,-Infinity,2**31,2**53,Number.MIN_VALUE,false,null,
               undefined,1n,Symbol(),{valueOf(){events.push(calls);return 19}}]) {
    try { special=x; let v=loop(edge,1,2300);print(v,Object.is(v,-0),calls) }
    catch(e){ print(e.name,calls) }
}
print(events);
""",
    'spill': """
let n=0;
function mutate(i){n++; if(i===5181)return {valueOf(){n++;return 89}};return i%11}
function run(f,k){
    let a=1,b=2,c=3,d=4,e=5,g=6,h=7,j=8,l=9,m=10,t=11,x=12,y=13,z=14;
    for(let i=0;i<k;i++){
        a+=b/11; b+=c/12; c+=d/13; d+=e/14; e+=g/15;
        g+=h/16; h+=j/17; j+=f(i); l+=m/18; m+=t/19;
        t+=x/20; x+=y/21; y+=z/22; z+=1/23;
    }
    return [a,b,c,d,e,g,h,j,l,m,t,x,y,z]
}
print(run(mutate,6211),n)
""",
    'host': """
function run(n){let s=0;for(let i=0;i<n;i++) s+=parseInt(i);return s}
print(run(9012))
""",
    'invalidated': """
let a={x:1},hits=0;
function change(i){if (i===1550)Object.defineProperty(a,"x",{get(){hits++;return i}});return i}
function run(f,o,n){let s=0;for(let i=0;i<n;i++)s+=o.x+f(i);return s}
print(run(change,a,3000),hits)
""",
    'signed_zero': """
let calls=0;
function sign(i){calls++;return i===3699 ? -0 : 1}
function test(f,n){let s=0;for(let i=0;i<n;i++)s+=1/f(i);return s}
print(test(sign,3700),calls)
""",
    'cold_continue': """
let hits=0;
function work(o,n) {
    let s=0,i=0;
    while(i<n){
        i++;
        if(i<1500){s+=o.x;continue}
        s+=i;
    }
    return s
}
print(work({get x(){hits++;return 1}},8000),hits)
""",
    'leaf': """
function add(x,y){return x+y}
let hits=0;
function wrapped(){return {valueOf(){hits++;return 4}}}
for(let i=0;i<10000;i++)add(i,1);
for(let x of [2147483647, wrapped(), "s", -0, 1.75, NaN, false, undefined, 15])
    print(add(x,1),hits);
""",
}
rng = Random(219337)
cases['random'] = driver + """
let pos, seen=0;
function update(i,x) {
    calls++;
    x.v=(x.v*17+i)|0;
    if(i===pos) {
        if(i%3===0) throw i;
        return { valueOf() { seen++; return x.v } };
    }
    return (x.v&2047)/8
}
for (let pair of """ + json.dumps([[rng.randrange(1100, 2000),rng.randrange(1<<30)] for _ in range(512)]) + """){
    pos=pair[0]; let x={v:pair[1]};
    try {print(loop(update,x,2010),calls,x.v,seen)}catch(i){print(i,calls,x.v,seen)}
}
"""
records = {}
for name, source in cases.items():
    path = output/(name+'.js')
    path.write_text(source)
    rows = records[name] = {'source':digest(path.read_bytes())}
    for mode, flags in [('stock',[]),('off',['--jit=off']),('on',['--jit=on']),
                        ('forced',['--jit=on','--jit-threshold=1','--jit-cache-size=16384'])]:
        binary = stock if mode == 'stock' else candidate
        if flags:
            flags.append('--jit-stats')
        p = subprocess.run([binary,*flags,'--script',path],capture_output=True,timeout=150)
        if p.returncode:
            raise RuntimeError((name,mode,p.returncode,p.stderr[-1800:]))
        if mode=='stock':
            oracle=p.stdout
            (output/(name+'.out')).write_bytes(oracle)
            rows['output']=digest(oracle)
            continue
        assert p.stdout == oracle, (name,mode,p.stdout[:300],oracle[:300])
        stats=json.loads(p.stderr.removeprefix(b'JIT '))
        rows[mode]={key:stats[key] for key in ('runtime_calls','runtime_errors','call_exits',
                                             'iterations','function_returns','interrupts')}
        if mode=='off':
            assert not any(rows[mode].values())
            continue
        if name=='leaf':
            assert stats['function_returns']>7000
        elif name=='cold_continue':
            assert stats['iterations']>5000 and not stats['runtime_calls'] and stats['unsupported']
        elif name=='invalidated':
            assert not stats['runtime_calls']
        else:
            assert stats['runtime_calls']>150, (name,mode,rows[mode])
            if name in ('binding','get','discard','roots','spill','numbers','random','throw'):
                assert stats['call_exits'], (name,mode)
            if name in ('throw','random'):
                assert stats['runtime_errors']
    print(name,rows['on'],flush=True)
(output/'summary.json').write_text(json.dumps(records,indent=2)+'\n')
