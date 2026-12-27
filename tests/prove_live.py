#!/usr/bin/env python3
"""prove_live.py CBANG FIRST COUNT [MODES]: programs of prove_cases.py and prove_fuzz.py's kind, changed while they
run: other lengths of arrays, other numbers in functions and tables, other functions. What one function relies on is
often said in another, so code that did not change itself must be made anew. All modes must print the same (`test`
ends at the first thing taken for certain that is not so)."""
import concurrent.futures as cf, os, random, re, shutil, subprocess, sys, tempfile, time
import prove_cases as pc

ROUNDS = int(os.environ.get('ROUNDS', '12'))

def source(r, seed):
    n = r.randrange(6, 16)
    cases = [pc.calls(r, 100000 + k) for k in range(n)]
    some = [c for c in pc.make(r.randrange(2, 10**6), 1, r.choice(['ref', 'len', 'g', 'l', 'h', 's', 'local', 'byte', 'param'])) if not c.unsafe]
    cases += [c for c in r.sample(some, min(len(some), 12))]
    text, at, _, ticks = pc.program(cases, 7)
    lines = text.split('\n')
    text = '\n'.join(lines).replace('int t = turn / 3 / 7;', f'int t = turn / 3 / 7 % {len(cases)};')
    return text.split('\n'), at, len(cases), ticks

def edit(r, lines, at, n):
    """another version of it"""
    lines = list(lines)
    for _ in range(r.choice([1, 1, 1, 2, 4])):
        k = r.random()
        if k < .3:                                      # a length
            name = r.choice(['GA', 'A', 'BB', 'PA', 'HA', 'a', 'M'])
            i = r.choice([i for i in range(at) if re.search(r'\b(int|byte|S|O@) ' + name + r'\[\d+\]', lines[i]) and '(' not in lines[i]])
            lines[i] = re.sub(r'(\b(?:int|byte|S|O@) ' + name + r'\[)\d+\]', lambda m: f'{m[1]}{r.choice([1, 2, 3, 4, 5, 6, 7, 16, 20])}]', lines[i])
        elif k < .45:                                   # a table
            i = r.choice([i for i in range(at) if re.match(r'const \w+ K\w?\[\]', lines[i])])
            v = [r.choice([0, 1, 2, 3, 4, 5, 9, 100, -1 if 'KB' not in lines[i] else 7]) for _ in range(r.choice([1, 3, 4, 4, 5]))]
            lines[i] = re.sub(r'\{.*\}', '{ ' + ', '.join(map(str, v)) + ' }', lines[i])
        elif k < .6:                                    # a helper: what it gives, or changes, or not
            i = r.choice([i for i in range(at) if re.match(r'(int|S|O@) \w+\(.*\{.*\}$', lines[i]) or 'int retn' in lines[i]])
            m = re.match(r'(int (?:retn|m\w+|set\w*|bump)\([^)]*\)) \{', lines[i])
            if m and r.random() < .6: lines[i] = m[1] + ' { ' + r.choice(['gx = N; ', 'try resize(L, 1); ', '', 'try free H; ', 'P = Q; ', 'GA[0] = N; ']) + 'return ' + r.choice(['0', '1', 'N', '3', '-1', 'gx']) + '; }'
        else:                                           # a number in a function, or one more use of what it was given
            i = at - 1 + r.randrange(n)
            nums = [m for m in re.finditer(r'(?<![\w.\[])\d+(?![\w.])(?!\) (?:int|byte|bool))', lines[i])]
            if nums: m = r.choice(nums); lines[i] = lines[i][:m.start()] + str(r.choice([0, 1, 2, 3, 4, 5, 6, 9, 60, 1000])) + lines[i][m.end():]
    return lines

def versions(cb, d, seed):
    """the sources it goes through, all of which compile"""
    r = random.Random(seed)
    lines, at, n, ticks = source(r, seed)
    out = []
    os.makedirs(d + '/changeable', exist_ok=True)
    for tries in range(ROUNDS * 3):
        new = edit(r, lines, at, n) if tries else lines
        text = '\n'.join(new)
        open(d + '/changeable/main.cbang', 'w').write(text)
        p = subprocess.run([cb, 'check', d], capture_output=True, text=True)
        if p.returncode:
            if not tries:                               # what it cannot say at all
                bad = {int(x) - at for x in re.findall(r'main\.cbang:(\d+):\d+: error', p.stderr + p.stdout)}
                bad |= {b - n - 2 for b in bad if b >= n}
                if not [b for b in bad if 0 <= b < n]: return [], 0, p.stderr
                for b in bad:
                    if 0 <= b < n: name = re.search(r'\b[cw]\d+\(', lines[at + n + 1 + b])[0]; lines[at - 1 + b] = 'int ' + name + ') { return 0; }'; lines[at + n + 1 + b] = f'case {b}: return try {name});'
                new = lines
                open(d + '/changeable/main.cbang', 'w').write('\n'.join(new))
                p = subprocess.run([cb, 'check', d], capture_output=True, text=True)
                if p.returncode: return [], 0, p.stderr
            else: continue
        lines = new
        out.append('\n'.join(new))
        if len(out) >= ROUNDS: break
    return out, ticks, ''

def live(cb, d, mode, texts, ticks, background):
    prove, _, cc = mode.partition(':')
    shutil.rmtree(d, ignore_errors=True); os.makedirs(d + '/changeable')
    env = dict(os.environ, CBANG_PROVE=prove, CBANG_THREADS='1', CBANG_BUDGET='100000')
    if not background: env['CBANG_NO_BACKGROUND_BUILD'] = '1'
    if cc: env['CBANG_CC'] = os.environ['CC_' + cc]
    main = d + '/changeable/main.cbang'
    open(main, 'w').write(texts[0])
    said = []
    with open(d + '/out', 'wb') as out, open(d + '/err', 'wb') as err:
        p = subprocess.Popen([cb, d, '--headless', '--paused', '--fps', '0'], stdout=out, stderr=err, env=env)
        try:
            for _ in range(600):
                if p.poll() is not None: break
                if subprocess.run([cb, 'status', d], capture_output=True, env=env).returncode == 0: break
                time.sleep(.05)
            for i, t in enumerate(texts):
                if p.poll() is not None: break
                if i:
                    open(main, 'w').write(t)
                    a = subprocess.run([cb, 'apply', d, '--quick'], capture_output=True, text=True, env=env, timeout=200)
                    said.append(a.returncode)
                    if a.returncode and p.poll() is None: said.append(re.sub(r'\S*/', '', (a.stdout + a.stderr))[-300:])
                subprocess.run([cb, 'step', d, str(ticks)], capture_output=True, env=env, timeout=200)
            time.sleep(.05)
            if p.poll() is None: subprocess.run([cb, 'quit', d], capture_output=True, env=env, timeout=60)
            rc = p.wait(60)
        except subprocess.TimeoutExpired: rc = 'timeout'; p.kill(); p.wait()
    return rc, open(d + '/out', encoding='latin1').read(), said, open(d + '/err', encoding='latin1').read()

def one(cb, top, seed, modes):
    d = f'{top}/v{seed}'
    texts, ticks, why = versions(cb, d, seed)
    shutil.rmtree(d, ignore_errors=True)
    if not texts: return seed, 0, 'refused', why[-300:]
    res = [live(cb, f'{d}-{k}', m, texts, ticks, seed % 2) for k, m in enumerate(modes)]
    bad = ''
    for m, x in zip(modes, res):
        hit = re.search(r'unproven: .*', x[3])
        if hit: bad = f'{m}: {hit[0]}'; break
        if x[0] not in (0,): bad = f'{m}: ends with {x[0]}: {x[3][-300:]}'; break
        if x[1] != res[0][1] or x[2] != res[0][2]:
            a, b = res[0][1].split('\n'), x[1].split('\n')
            k = next((k for k, (p, q) in enumerate(zip(a, b)) if p != q), min(len(a), len(b)))
            bad = f'{modes[0]} and {m} differ: applies {res[0][2]} {x[2]}, line {k}: {a[k:k+1]} {b[k:k+1]}'; break
    if bad:
        for i, t in enumerate(texts): open(f'{top}/seed{seed}-{i:02}.cbang', 'w').write(t)
    elif not os.environ.get('KEEP'):
        for k in range(len(modes)): shutil.rmtree(f'{d}-{k}', ignore_errors=True)
    return seed, len(texts), bad, sum(1 for s in res[0][2] if s == 0)

if __name__ == '__main__':
    cb = os.path.abspath(sys.argv[1]); first, count = int(sys.argv[2]), int(sys.argv[3]); modes = sys.argv[4:] or ['test', '0']
    top = os.environ.get('OUT') or tempfile.mkdtemp(prefix='cbang-live.'); os.makedirs(top, exist_ok=True)
    n = applied = bugs = refused = 0
    with cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '4'))) as x:
        for seed, k, bad, ok in x.map(lambda s: one(cb, top, s, modes), range(first, first + count)):
            if bad == 'refused': refused += 1; print(f'seed {seed}: does not compile: {ok}') if os.environ.get('SAY') else None; continue
            n += 1; applied += ok
            if bad: bugs += 1; print(f'BUG seed {seed}: {bad}', flush=True)
    print(f'{n} programs changed {applied} times while they ran, in modes {" ".join(modes)}, {refused} refused by the compiler, {bugs} bugs')
    sys.exit(bugs > 0)
