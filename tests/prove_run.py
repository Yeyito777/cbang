"""What prove_fuzz.py and prove_cases.py share: programs put together from cases, each a line of its own, run in
several modes that must print the same. A mode is a value of CBANG_PROVE, or that and `:NAME` for the C compiler in
the variable CC_NAME (`1:clang`),
or `@NAME` for another cbang in CB_NAME (`0@old`). `test` ends a program at the first thing taken for certain that is not so."""
import collections, concurrent.futures as cf, itertools, os, re, shutil, subprocess, sys, tempfile

Case = collections.namedtuple('Case', 'name text call unsafe')

def run(cb, d, mode, ticks, unsafe, budget=None, timeout=100):
    mode, _, other = mode.partition('@')
    prove, _, cc = mode.partition(':')
    if other:                                       # one from before `inline`
        cb = os.environ['CB_' + other]
        with open(d + '/changeable/main.cbang') as f: src = f.read()
        # Mixed cases need the generated C source and header on both sides.
        shutil.copytree(d + '/changeable', d + '-' + other + '/changeable', dirs_exist_ok=True)
        d += '-' + other
        with open(d + '/changeable/main.cbang', 'w') as f: f.write(re.sub(r'^inline ', '', src, flags=re.M))
    env = dict(os.environ, CBANG_NO_BACKGROUND_BUILD='1', CBANG_PROVE=prove, CBANG_JOBS='1', CBANG_THREADS=os.environ.get('CBANG_THREADS', '1'))      # what `parallel` spends depends on which thread did how much
    if cc: env['CBANG_CC'] = os.environ['CC_' + cc]
    env.setdefault('CBANG_BUDGET', str(budget or 100000))
    shutil.rmtree(d + '/binary', ignore_errors=True)
    try:
        r = subprocess.run([cb, d] + (['--allow', 'unsafe'] if unsafe else []) + ['--headless', '--fps', '0', '--ticks', str(ticks)], capture_output=True, env=env, timeout=timeout)
    except subprocess.TimeoutExpired:
        return -99, '', 'timeout'
    return r.returncode, r.stdout.decode('latin1'), re.sub(r'cbang: running .*', '', r.stderr.decode('latin1'))

def check(cb, d):
    r = subprocess.run([cb, 'check', d], capture_output=True, env=dict(os.environ))
    return r.returncode, r.stdout.decode('latin1') + r.stderr.decode('latin1')

def build(cb, d, cases, program, runs, refused):
    """writes the program without the cases that the compiler refuses"""
    while cases:
        src, at, calls, ticks = program(cases, runs)
        os.makedirs(d + '/changeable', exist_ok=True)
        with open(d + '/changeable/main.cbang', 'w') as f: f.write(src)
        for name, text in beside.items():               # C files, for a program that includes the header
            if 'include "side.h"' in src:
                with open(f'{d}/changeable/{name}', 'w') as f: f.write(text)
        rc, out = check(cb, d)
        if not rc: return cases, at, ticks
        bad = set()
        for line, why in re.findall(r'main\.cbang:(\d+):\d+: error: (.*)', out):
            k = int(line) - at
            if calls <= int(line) < calls + len(cases): k = int(line) - calls
            if not 0 <= k < len(cases): sys.exit(f'{d}: the frame does not compile: {line}: {why}')
            if k not in bad: refused.append((re.sub(r"'[^']*'|\d+|\b[a-z]\d+\b", '_', why)[:90], cases[k])); bad.add(k)
        if not bad: sys.exit(f'{d}: {out[:600]}')
        cases = [c for i, c in enumerate(cases) if i not in bad]
    return cases, 0, 0

beside = {}

def first_difference(a, b):
    for x, y in itertools.zip_longest(a.split('\n'), b.split('\n')):
        if x != y: return x, y

def run_program(cb, top, name, cases, program, modes, runs=7, budget=None):
    """-> [(case, what)], how many cases ran, refused"""
    d = f'{top}/{name}'
    found, refused = [], []
    cases = list(cases)
    fresh, outs = True, {}
    while cases:
        if fresh: cases, at, ticks = build(cb, d, cases, program, runs, refused); outs = {}; fresh = False
        if not cases: break
        for m in modes:
            if m in outs: continue
            rc, out, err = run(cb, d, m, ticks, cases[0].unsafe, budget)
            hit = re.search(r'unproven: .*?main\.cbang:(\d+):(\d+): (.*)', err)
            if hit:
                k = int(hit[1]) - at
                if not 0 <= k < len(cases):
                    last = re.findall(r'^(\d+) \d+ (?:gives|leaves)', out, re.M)          # in what the cases share: the case after the last that printed
                    k = min(int(last[-1]) + 1, len(cases) - 1) if last else 0
                    shutil.copy(d + '/changeable/main.cbang', f'{top}/{name}-shared.cbang')
                    found.append((cases[k], f'{m}: {hit[0].split("main.cbang")[1]} (shared code; near this case)'))
                else: found.append((cases[k], f'{m}: col {hit[2]}: {hit[3]}'))
                cases = cases[:k] + cases[k + 1:]; fresh = True
                break
            if rc:
                last = re.findall(r'^(\d+) \d+ (?:gives|leaves)', out, re.M)
                k = int(last[-1]) if last else 0
                shutil.copy(d + '/changeable/main.cbang', f'{top}/{name}-stop{rc}.cbang')
                found.append((cases[min(k, len(cases) - 1)], f'{m}: stops, {rc}: {err[-300:]!r} (at or after this one)'))
                cases = cases[:k] + cases[min(k + 2, len(cases)):]; fresh = True
                break
            outs[m] = out, err
        if fresh: continue
        for m in modes[1:]:
            if outs[m] == outs[modes[0]]: continue
            fresh = True
            pair = first_difference(outs[modes[0]][0], outs[m][0]) or first_difference(outs[modes[0]][1], outs[m][1])
            k = None
            for s in pair:
                g = re.match(r'(\d+) \d+ (?:gives|leaves)', s or '')
                if g: k = int(g[1]); break
            if k is None:                       # an Error tells its line
                for s in pair:
                    g = re.search(r':(\d+)\)?', s or '')
                    if g and 0 <= int(g[1]) - at < len(cases): k = int(g[1]) - at; break
            if k is None or k >= len(cases):
                shutil.copy(d + '/changeable/main.cbang', f'{top}/{name}-differs.cbang')
                found.append((cases[0], f'{modes[0]} and {m} differ somewhere: {pair}')); return found, len(cases), refused
            found.append((cases[k], f'{modes[0]} and {m} differ: {pair[0]!r} {pair[1]!r}'))
            cases = cases[:k] + cases[k + 1:]
            break
        if not fresh: break
    if not os.environ.get('KEEP'):
        for x in [d] + [f'{d}-{m.partition("@")[2]}' for m in modes if '@' in m]: shutil.rmtree(x, ignore_errors=True)
    return found, len(cases), refused

def run_cases(cb, cases, program, modes, size=None):
    size = size or int(os.environ.get('SIZE', '100'))
    chunks = []
    for us in (False, True):
        l = [c for c in cases if bool(c.unsafe) == us]
        chunks += [l[i:i + size] for i in range(0, len(l), size)]
    run_programs(cb, chunks, program, modes)

def run_programs(cb, chunks, program, modes, runs=7):
    cb = os.path.abspath(cb)
    top = os.environ.get('OUT') or tempfile.mkdtemp(prefix='cbang-cases.')
    os.makedirs(top, exist_ok=True)
    n = ran = 0
    refused = collections.Counter(); example = {}
    seen = collections.Counter()
    def one(k):
        try: return run_program(cb, top, f'p{k}', chunks[k], program, modes, runs)
        except SystemExit as e: return [(chunks[k][0], str(e))], 0, []
    with cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '4'))) as x:
        for k, (found, m, ref) in enumerate(x.map(one, range(len(chunks)))):
            ran += m + len(found)
            for why, c in ref: refused[why] += 1; example.setdefault(why, c.text)
            for c, what in found:
                n += 1
                print(f'BUG {c.name}\n    {what}\n    {c.text}\n    called: {c.call}', flush=True)
            if n and os.environ.get('FIRST'): print(f'{n} bugs', flush=True); os._exit(1)
            if k % 20 == 19: print(f'... {k + 1} of {len(chunks)} programs, {ran} cases, {n} bugs', flush=True)
    print(f'{len(chunks)} programs, {ran} cases in modes {" ".join(modes)}, {sum(refused.values())} refused by the compiler, {n} bugs')
    if os.environ.get('SAY'):
        for why, c in refused.most_common(60): print(f'  refused {c}: {why}\n      {example[why][:400]}')
    if not n and not os.environ.get('KEEP') and not os.environ.get('OUT'): shutil.rmtree(top, ignore_errors=True)
    sys.exit(n > 0)
