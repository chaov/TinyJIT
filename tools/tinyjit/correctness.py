"""Run semantic gates. Never use a failed run to approve a speed result."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import tempfile
import os
import sys

ROOT = Path(__file__).resolve().parents[2]
PIN = 'e4fbf57745c6aae3d1f12f181ecef78b1665d812'


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def tree_hash(tests):
    h = sha256()
    for folder in ('harness', 'test'):
        for f in sorted((tests / folder).rglob('*')):
            if f.is_file():
                h.update(f.relative_to(tests).as_posix().encode() + b'\0' + sha256(f.read_bytes()).digest())
    return h.hexdigest()


def main():
    os.chdir(ROOT)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--stock', type=Path, required=True, help='upstream QuickJS-NG build directory')
    parser.add_argument('--san', type=Path, required=True)
    parser.add_argument('--tests', type=Path, default=Path('test262'))
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    stock, build, san = (x.resolve() for x in (args.stock, args.build, args.san))
    tests = args.tests.resolve()
    stats = dict(ok=False, binary={k:digest(b/'qjs') for k,b in
                 [('stock',stock),('build',build),('san',san)]}, commands=[])
    def save():
        (out/'correctness.json').write_text(json.dumps(stats,indent=2)+'\n')
    save()

    def checked(name, cmd, cwd=ROOT, expected=()):
        log = out/(name+'.log')
        stats['commands'].append(list(map(str,cmd)))
        save()
        with log.open('wb') as f:
            p = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, timeout=1200)
        if p.returncode not in (0,*expected):
            raise RuntimeError(f'{name} failed; see {log}')
        return log.read_text(errors='replace')
    stats['inputs'] = tree_hash(tests)
    if stats['inputs'] != '6928637a6586fbfe933d30f0bc621a8771c6e89c8c904cb0b601df9fab20abc8':
        raise RuntimeError('Test262 input drift')
    if digest(Path('test262.conf')) != 'fbdeeb1b93a32fcbe678ee78e3da0860c9cfdeb98c9cf281b382a70ec00f8b05':
        raise RuntimeError('Test262 configuration changed')
    with tempfile.TemporaryDirectory() as temp:
        tmp=Path(temp)
        for mode,b in [('stock',stock), ('build',build)]:
            exe=tmp/('host-'+mode)
            checked('compile-'+mode,['cc','-O2','-Iinclude',*(['-DINTERPRETER_ONLY'] if b==stock else []),
                    'tests/tinyjit/audit/host.c',b/'libqjs.a','-lm','-ldl','-o',exe])
            checked('host-'+mode,[exe])
        for mode,b,n,count in [('build',build,100000,100000),('san',san,2000,4096)]:
            checked('ctest-'+mode,['ctest','--test-dir',b,'--no-tests=error','--output-on-failure'])
            checked('stress-'+mode,[sys.executable,'-B','tests/tinyjit/run.py',b/'qjs','--stress',str(n)])
            checked('soak-'+mode,[b/'jit-soak','rounds',str(count),'100','8421' if b==build else '991'])
        checked('api',[build/'api-test'])
        checked('local',[build/'run-test262','-t','1','-c','tests/tests.conf'])
        if not (tests/'test').is_dir():
            raise RuntimeError('missing Test262 checkout')
        if (tests/'.git').exists():
            head=subprocess.check_output(['git','-C',tests,'rev-parse','HEAD'],text=True).strip()
            if head!=PIN or subprocess.check_output(['git','-C',tests,'status','--porcelain']):
                raise RuntimeError('unexpected Test262 revision or local changes')
        (tmp/'test262').symlink_to(tests,target_is_directory=True)
        for folder in ('harness','test'):
            if not (tests/folder).is_dir():
                raise RuntimeError('incomplete Test262')
        # The extra binary changes only the JIT threshold, no changes to tests or filters.
        src = Path('tests/test262/run-test262.c').read_text()
        before='return JS_NewRuntime3(&options);'
        if src.count(before)!=1:
            raise RuntimeError('review threshold injection')
        (tmp/'threshold.c').write_text(src.replace(before,
            'JSRuntime *rt = JS_NewRuntime3(&options); if (rt) JS_SetJITThreshold(rt,1); return rt;'))
        checked('compile-forced',['cc','-O3','-DNDEBUG','-D_GNU_SOURCE','-DQUICKJS_NG_BUILD',
                '-funsigned-char','-Iinclude','-Isrc/core',tmp/'threshold.c',build/'libqjs-libc.a',build/'libqjs.a',
                '-lm','-ldl','-o',tmp/'forced'])
        oracle=None
        for key,exe in [('original',stock/'run-test262'),('default',build/'run-test262'),('forced',tmp/'forced')]:
            filename=key+'.err'
            conf=re.sub(r'^errorfile=.*$', 'errorfile='+filename,Path('test262.conf').read_text(),flags=re.M)
            (tmp/'comparison.conf').write_text(conf)
            (tmp/filename).touch()
            log=checked(key,[exe,'-t','4','-c','comparison.conf','-a','-u'],tmp,(1,))
            match=re.search(r'Result: (\d+)/(\d+) errors, (\d+) excluded, (\d+) skipped',log)
            if not match or tuple(map(int,match.groups()[1:])) != (82550,4842,5746):
                raise RuntimeError('suite incomplete or filters changed')
            errors=sorted((tmp/filename).read_text().splitlines())
            (out/filename).write_text('\n'.join(errors)+'\n')
            if len(errors)!=int(match[1]):
                raise RuntimeError('inconsistent failure report')
            if oracle is None:
                oracle=errors
            if errors!=oracle:
                raise RuntimeError('Test262 difference requires review')
    if len(oracle) != 64:
        raise RuntimeError('stock error count changed')
    stats.update(ok=True, test262=PIN, config=digest(Path('test262.conf')))
    save()
    print('Semantic checks complete. Review external platform and budget checks separately.')


if __name__=='__main__':
    main()
