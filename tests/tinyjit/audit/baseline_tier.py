"""Differential coverage of Baseline spans, including throwing Runtime calls."""
import hashlib
import json
from pathlib import Path
import random
import subprocess
import sys

stock, qjs, out = map(Path, sys.argv[1:])
out.mkdir(parents=True, exist_ok=True)
cases = {
    "property": """
'use strict';
let trace=[];
function read(x){return x.child.value}
let target={child:{value:5}};
for(let i=0;i<1200;i++)read(target);
print(read(target));
delete target.child;
Object.setPrototypeOf(target,{get child(){trace.push('getter');return {value:7}}});
print(read(target));
const proxy=new Proxy(target,{get(t,k,r){trace.push(k);return Reflect.get(t,k,r)}});
print(read(proxy),trace);
Object.setPrototypeOf(target,{get child(){throw Error('boom')}});
try{read(proxy)}catch(e){print(e.stack)}
print(read({child:{value:9}}),trace);
""",
    "call": """
let trace=[];
function invoke(o,x){let method=o.method;return method(x,o)}
function receiver(o,x){return o.method(x)}
const obj={name:'ok',method(x,o){trace.push(this===obj?'member':'ordinary');return x?this?.name:o?.name}};
for(let n=0;n<1800;n++)invoke(obj,0),receiver(obj,1);
obj.method=new Proxy(obj.method,{apply(t,x,args){trace.push(args.length);return Reflect.apply(t,x,args)}});
print(invoke(obj,0),receiver(obj,1));
obj.method=function(){throw new RangeError('call')};
try{invoke(obj,1)}catch(e){print(e.stack)}
print(trace.slice(-9));
""",
    "stack": """
const gen=Function('a','b','c','d','e','return [a,b,c,d,e]');
function build(o) {let p=o.x; p=o.b(p,o.y,o.z); return p.inner}
let arr={ x:{a:1}, y:2, z:3, b(x,y,z){return {inner:[x.a,y,z,arguments.length]}}};
for(let i=0;i<1050;i++)build(arr);
print(build(arr),gen(1,2,3,4,5));
function branch(o,k){return (k?o.left:o.right).deep.method(k).value;}
let a={deep:{method(n){return {value:n}}}}, o={left:a,right:a};
for(let i=0;i<4096;i++)branch(o,i&1);
print(branch(o,0),branch(o,1));
""",
    "scope": """
let n=0;
function make() {
  let obj={x:{y:42}};
  function read(){return obj.x.y}
  for(let i=0;i<1500;i++)read();
  print(read());
  obj={get x(){n++;return {y:80}}}; print(read(),n);
  let f=()=>a.x.y;
  try{f()}catch(e){print(e.stack)}
  let a={x:{y:1}};print(f())
}
make()
""",
    "exception": """
let effects=0;
function call(o) {
    try { return o.x.val(3,o); }
    catch (e) { return e.message+':'+effects; }
    finally { effects++; }
}
let obj={x:{val(a,o){if(o.fail)throw Error('failure');return a}}};
for(let i=0;i<1450;i++)call(obj);
obj.fail=true; print(call(obj),effects);
obj.fail=false;print(call(obj),effects);
""",
    "this": """
let calls=0;
function strict(){'use strict';return this.x.y}
function sloppy(){return this.valueOf().x}
let recv={x:{y:3},valueOf(){calls++;return this.x}};
for(let i=0;i<1500;i++){strict.call(recv);sloppy.call(recv)}
try{strict.call(null)}catch(e){print(e.name)}
print(strict.call(recv),sloppy.call(recv),typeof sloppy.call(4),calls)
""",
}
rng = random.Random(827813)
data = json.dumps([[rng.randrange(1, 255), rng.randrange(5)] for _ in range(640)])
cases["random"] = """
let calls=0, reads=0;
function load(o, i) { return o.api.step(i,o).value }
function run(a) {
  let x={api:{step(i,o){calls++;return {value:i + (o.other||0)}}}};
  let total=0;
  for(let i=0;i<1100;i++)total+=load(x,i);
  for(let [v,kind] of a) {
    if(kind===0) x.other=v;
    if(kind===1) x.api={get step(){reads++;return function(i){calls++;return {value:i+reads}}}};
    if(kind===2) x = {api:{step(i){calls++;if(i&1)throw Error('odd');return {value:i}}}};
    if(kind===3) x = new Proxy(x,{get(t,k,r){reads++; return Reflect.get(t,k,r)}});
    if(kind===4) x.other=0;
    try{total+=load(x,v)}catch(e){total--}
  }
  return [total,calls,reads];
}
print(JSON.stringify(run("""+data+""")));
"""
result = {}
for name, source in cases.items():
    test = out/(name+'.js')
    test.write_text(source)
    expected = subprocess.check_output([stock, test], timeout=120)
    row = {}
    for mode, args in {
        "on": ['--jit=on'],
        "forced": ['--jit=on','--jit-threshold=1','--jit-cache-size=32768'],
        "off": ['--jit=off'],
    }.items():
        p = subprocess.run([qjs,*args,'--jit-stats',test], capture_output=True, timeout=120)
        if p.returncode or p.stdout != expected:
            raise RuntimeError((name,mode,p.returncode,p.stdout,expected,p.stderr[:1500]))
        counters = json.loads(p.stderr.removeprefix(b'JIT '))
        row[mode] = {k:counters[k] for k in
                     ('baseline_compiled','baseline_entries','baseline_bytes','entries','peak_mapped_bytes')}
        if (row[mode]['baseline_entries'] == 0) != (mode == 'off'):
            raise ValueError((name,mode,row))
    result[name] = dict(row, input=hashlib.sha256(test.read_bytes()).hexdigest(),
                       result=hashlib.sha256(expected).hexdigest())
    (out/(name+'.out')).write_bytes(expected)
    print(name,row["on"]["baseline_entries"],row["forced"]["baseline_entries"], flush=True)
(out/'summary.json').write_text(json.dumps(result, indent=2)+'\n')
