#!/usr/bin/env python3
"""prove_fuzz.py CBANG FIRST COUNT: small random programs, each run with the checks that cannot fail left out and with
all of them (CBANG_PROVE=0), and with all of them where a proven one ends the program if it fails (=test). What they print, the budget they use and every Error with its line must be the same."""
import concurrent.futures as cf, os, random, re, shutil, subprocess, sys, tempfile

# length (0: not known here), may be written, of ints (else bytes)
ARRAYS = {'G': (32, True, True), 'S': (7, True, True), 'B': (256, True, False), 'L': (0, True, True), 'K': (16, False, True), 'KB': (5, False, False)}
CONSTS = [0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 127, 128, 255, 256, -1, -2, -8, 2147483647, -2147483647, 1073741824, 65535]
HEAD = '''
struct Node { int v; int a[8]; byte tag; Node@ next; }
struct Pos { int at; int end; byte k; short w; }
enum Kind { RED, GREEN, BLUE }
error Odd;
const int K[] = { 3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3 };
const byte KB[] = { 0, 4, 1, 3, 2 };
int G[32]; int S[7]; byte B[256]; int L[*]; int g; int h; byte small; Kind kind; Pos P; Node@ one; Node@ two; int turn;
'''

class Gen:
    def __init__(s, seed):
        s.r = random.Random(seed); s.funcs = []; s.n = 0; s.tame = s.r.random()
    def name(s, p='x'): s.n += 1; return f'{p}{s.n}'
    def pick(s, l): return s.r.choice(l)
    def chance(s, p): return s.r.random() < p

    # ---- what is in scope: ints (readable), sets (writable ints), arrays {name: (length text, writable, wide)}
    def atom(s):
        k = s.r.random()
        if k < .62 and s.ints: return s.pick(s.ints[-6:] if s.chance(.6) else s.ints)
        if k < .74: return f'len({s.pick(list(s.arr))})'
        if k < .97: return str(s.pick(CONSTS[:14] if s.chance(.8) else CONSTS))
        return '(int)kind'
    def e(s, d=2):
        k = s.r.random()
        if d == 0 or k < .3: return s.atom()
        a = s.e(d - 1)
        if k < .55: return f'({a} + {s.small()})' if s.chance(.5) else f'({a} - {s.small()})'
        if k < .62: return f'({a} & {s.pick([1, 3, 7, 15, 31, 255, 6, -8])})'
        if k < .68: return f'({a} % {s.pick([2, 3, 7, 8, 16, 32, 256])})'
        if k < .72: return f'({a} / {s.pick([2, 3, 4, 8, -3])})'
        if k < .76: return f'({a} >> {s.pick([1, 2, 3, 24, 28])})'
        if k < .79: return f'({a} << {s.pick([1, 2, 3])})'
        if k < .84: return f'({a} * {s.pick([2, 3, 4, -1])})'
        if k < .87: return f'(int)(byte)({a})'
        if k < .89: return f'(int)(short)({a})'
        if k < .93: b = s.e(d - 1); return f'({a} {s.pick("<>")} {b} ? {a} : {b})'
        if k < .945: return f'{s.pick(["min", "max"])}({a}, {s.e(d - 1)})'
        if k < .95: return s.pick(['popcount({})', 'clz({})', 'ctz((ulong)(long){})']).format(f'(uint)({a})')
        if k < .965: return f'({s.cond(0)} ? {a} : {s.e(d - 1)})'
        return f'({a} {s.pick(["+", "-", "*", "|", "^", "&"])} {s.e(d - 1)})'
    def small(s): return str(s.pick([1, 1, 1, 2, 3, 4])) if s.chance(.8) else s.atom()
    def cond(s, d=1):
        if d and s.chance(.25): return f'({s.cond(0)} {s.pick(["&&", "||"])} {s.cond(0)})'
        if s.chance(.05): return f'!({s.cond(0)})'
        if s.chance(.04): return f'alive({s.pick(["one", "two"])})'
        o = s.pick(['<', '<', '<', '<=', '>', '>=', '>=', '==', '!='])
        b = f'len({s.pick(list(s.arr))})' if s.chance(.45) else s.e(1)
        if s.chance(.2): b = f'{b} - {s.pick([1, 2, 3, 4])}'
        return f'{s.e(1)} {o} {b}'
    def index(s, a):                    # a constant outside the array would not compile
        i = s.any_index(a)
        fixed = re.sub(r'len\([^)]*\)|\((int|byte|short)\)', '', i)
        return i if re.search('[a-zA-Z]', fixed) or i.isdigit() and int(i) < s.arr[a][0] else f'(g & 0) + {i}'
    def any_index(s, a):
        n = s.arr[a][0]
        k = s.r.random()
        if s.chance(s.tame) and n: return f'{s.e(1)} & {n - 1}' if n & (n - 1) == 0 else f'(int)((uint)({s.e(1)}) % {n}u)'
        if k < .45 and s.ints:
            i = s.pick(s.ints[-3:])
            return i if s.chance(.5) else f'{i} {s.pick("+-")} {s.pick([1, 1, 2, 3])}'
        if k < .55 and n and n & (n - 1) == 0: return f'{s.e(1)} & {n - 1}'
        if k < .62 and n: return f'{s.e(1)} % {n}'
        if k < .68: return f'len({a}) - {s.pick([1, 1, 2])}'
        if k < .73 and n: return str(s.r.randrange(n))
        return s.e(1)
    def read(s):
        a = s.pick(list(s.arr))
        return f'{a}[{s.index(a)}]'
    def place(s):
        k = s.r.random()
        if k < .7: return s.pick(s.sets)
        return s.pick(['g', 'h', 'P.at', 'P.end'])
    def writable(s): return s.pick([a for a in s.arr if s.arr[a][1]])

    def block(s, d, n=None):
        ints, sets, arr = list(s.ints), list(s.sets), dict(s.arr)
        out = []
        for _ in range(n or s.r.randint(1, 4)): out.append(s.stmt(d))
        s.ints, s.sets, s.arr = ints, sets, arr
        return '{\n' + '\n'.join(out) + '\n}'
    def stmt(s, d):
        k = s.r.random()
        if d == 0: k *= .66
        if k < .1:
            t = s.pick(['int'] * 6 + ['byte', 'short', 'uint', 'long']); v = s.name()
            x = s.e() if t == 'int' else f'({t})({s.e()})'
            r = f'{t} {v} = {x};'
            if t in ('int', 'byte', 'short'): s.ints.append(v)
            else: s.ints.append(f'(int){v}')
            if t == 'int': s.sets.append(v)
            return r
        if k < .17:
            v = s.name(); r = f'int {v} = try {s.read()};' if s.chance(.8) else f'int {v} = {s.read()} catch {s.pick([0, 1, 7, 200])};'
            s.ints.append(v); s.sets.append(v); return r
        if k < .25: return f'{s.place()} {s.pick(["+=", "+=", "-=", "=", "=", "&=", "^=", ">>="])} {s.e(1) if s.chance(.8) else s.small()};'.replace('>>= ', '>>= 1 + 0 * ')
        if k < .30: return f'{s.place()}{s.pick(["++", "++", "--"])};'
        if k < .35: return f'try {s.place()} = {s.read()};'
        if k < .47:
            a = s.writable(); x = s.e(1)
            if s.arr[a][2]: return f'try {a}[{s.index(a)}] {s.pick(["=", "+=", "^="])} {x};'
            return f'try {a}[{s.index(a)}] = (byte)({x});'
        if k < .49:
            a = s.writable(); x = s.e(1)
            return f'try {a}[{s.index(a)}] = (byte)(({s.read()}) + ({s.read()}));'
        if k < .51: return f'if ({s.cond()}) {{ {s.pick(["fail Odd;", "return " + s.atom() + ";"])} }}'
        if k < .53:
            v = s.place(); return f'try {v} {s.pick(["/=", "%="])} {s.e(1)};' if s.chance(.5) else f'{v} = {s.e(1)} / ({s.e(1)}) catch {s.atom()};'
        if k < .555: return s.pick([f'try push(L, {s.e(1)});', f'try resize(L, {s.e(1)} & 15);', f'try resize(L, {s.pick([0, 3, 9, 16])});', 'try resize(L, len(L) / 2);'])
        if k < .585: return s.node()
        if k < .60 and s.arr_bytes():
            a = s.pick(s.arr_bytes()); f = s.pick(['get_int', 'get_short'])
            return f'try {s.place()} = {f}({a}, {s.index(a)});'
        if k < .605 and s.arr_bytes():
            a = s.pick(s.arr_bytes()); f = s.pick([f'find({a}, {s.e(1)})', f'find({a}, {s.e(1)}, {s.e(1)})', f'find({a}, KB[1:3])', f'find({a}, KB[2:2], {s.e(1)})', f'find({a}, "I")', f'find_any({a}, KB, {s.e(1)})', f'skip({a}, KB)', f'skip({a}, "%Jo", {s.e(1)})', f'count({a}, {s.e(1)})', f'compare({a}, KB)'])
            return f'try {s.place()} = {f};' if ':' in f else f'{s.place()} = {f};'
        if k < .61: return f'try {s.pick(["put_int", "put_short"])}(B, {s.index("B")}, {s.e(1)});'
        if k < .66 and s.funcs: return s.call()
        if k < .66: return f'g += {s.atom()};'
        if k < .78:
            c = s.cond(); r = f'if ({c}) {s.block(d - 1)}'
            if s.chance(.4): r += f' else {s.block(d - 1)}'
            return r
        if k < .80 and s.loops: return f'if ({s.cond()}) {{ {s.pick(["break", "continue"])}; }}'
        if k < .82:
            cases = ''.join(f'case {i}: {s.block(0, 1)}\n' for i in s.r.sample(range(-1, 9), 3))
            return f'switch ({s.e(1)}) {{ {cases} default: {s.block(0, 1)} }}'
        if k < .84:
            n = s.pick([1, 4, 8, 16, 256]); a = s.name('t'); t = s.pick(['int', 'byte'])
            s.arr[a] = (n, True, t == 'int')
            return f'{t} {a}[{n}];' + (f' fill({a}, {s.pick([1, 3, 7, 200])});' if s.chance(.6) else '')
        return s.loop(d)
    def arr_bytes(s): return [a for a in s.arr if not s.arr[a][2]]
    def node(s):
        o = s.pick(['one', 'two'] + s.nodes)
        return s.pick([f'try {o}.v += {s.e(1)};', f'try {o}.a[{s.e(1)} & 7] = {s.e(1)};', f'try {o}.a[(g & 0) + {s.e(1)}] += {o}.v;', f'try g = {o}.a[{s.e(1)} & 7];',
                       f'if (alive({o})) {{ try {o}.v = {s.atom()}; g += try {o}.v; }}', f'if ({s.cond(0)}) {{ try free {o}; }}', f'try free {o};',
                       'one = try new Node;', 'two = one;', 'two = try new Node;', f'one.v = 1 catch {{ g++; }}'])
    def call(s):
        f, ps = s.pick(s.funcs)
        a = []
        for p in ps:
            if p == 'i': a.append(s.e(1))
            elif p == 'r': a.append(s.pick(s.sets + ['g', 'h']))
            else:
                l = [x for x in s.arr if x != 'L' and s.arr[x][2] == (p in 'vw') and (s.arr[x][1] or p in 'vb')]
                x = s.pick(l)
                if s.chance(.3): x += s.pick([f'[{s.small()}:]', f'[:{s.e(1)}]', f'[{s.small()}:{s.e(1)}]'])
                a.append(x)
        c = f'{f}({", ".join(a)})'
        return f'{s.place()} = {c} catch {s.atom()};' if s.chance(.35) else f'{s.place()} = try {c};'
    def loop(s, d):
        ints, sets = list(s.ints), list(s.sets)
        s.loops += 1
        k = s.r.random(); v = s.name('i')
        end = f'len({s.pick(list(s.arr))})' if s.chance(.6) else s.atom()
        if s.chance(.25): end += f' - {s.pick([1, 2, 3, 4])}'
        if s.chance(.1): end += f' + 1'
        by = s.pick([1, 1, 1, 1, 2, 3, 4])
        step = f'{v}++' if by == 1 else f'{v} += {by}'
        t = s.pick(['int'] * 8 + ['long', 'short', 'uint']) if k < .5 else 'int'
        first = s.pick(['0', '0', '0', '0', '1', s.atom()])
        s.ints.append(v if t in ('int', 'short') else f'(int){v}')
        if t == 'int' and s.chance(.15): s.sets.append(v)
        if t == 'uint': end = f'(uint)({end})'
        frm = first if t == 'int' else f'({t})({first})'
        if k < .5: r = f'for ({t} {v} = {frm}; {v} {s.pick(["<", "<", "<", "<=", "!="])} {end}; {step}) {s.block(d - 1)}'
        elif k < .65: r = f'for (int {v} = {end}; {v} {s.pick([">", ">="])} {s.pick(["0", "0", "1", s.atom()])}; {step.replace("+", "-")}) {s.block(d - 1)}'.replace(f'(int){v}', v)
        elif k < .75: r = f'for (int {v} = {end} - 1; {v} >= 0; {step.replace("+", "-")}) {s.block(d - 1)}'
        elif k < .9:
            both = f' && {s.cond(0)}' if s.chance(.3) else ''
            b = s.block(d - 1)
            bump = f'{v} += {s.pick(["1", "1", "2", "1 + (g & 3)", "1 + (h & 1)"])};'
            b = '{\n' + bump + b[1:] if s.chance(.3) else b[:-1] + bump + '\n}'
            r = f'int {v} = 0;\nwhile ({v} < {end}{both}) {b}'
        else:
            r = f'for (Node@ {v}n in Node) ' + (s.nodes.append(v + 'n'), s.block(d - 1), s.nodes.pop())[1]
            r = f'int {v} = 0; ' + r
        s.loops -= 1
        s.ints, s.sets = ints, sets
        return '{ ' + r + ' }' if not r.startswith('for') else r
    def func(s):
        f = s.name('f'); ps = [s.pick('iiirrvvwwbbc') for _ in range(s.r.randint(1, 5))]
        s.ints, s.sets, s.nodes, s.loops = ['g', 'h', 'P.at', '(int)small', 'P.end'], [], [], 0
        s.arr = dict(ARRAYS)
        l = []
        for p in ps:
            v = s.name({'i': 'a', 'r': 'r'}.get(p, p))
            if p == 'i': l.append(f'int {v}'); s.ints.append(v); s.sets.append(v)
            elif p == 'r': l.append(f'int& {v}'); s.ints.append(v); s.sets.append(v)
            else:
                l.append({'v': 'const int[]', 'w': 'int[]', 'b': 'const byte[]', 'c': 'byte[]'}[p] + f' {v}')
                s.arr[v] = (0, p in 'wc', p in 'vw')
        s.sets.append('o'); s.ints.append('o')
        b = s.block(3, s.r.randint(3, 7))
        s.funcs.append((f, ps))
        return f'int {f}({", ".join(l)}) {{\nint o = 0;\n{b[1:-1]}\nreturn o;\n}}'
    def program(s, nf, nt):
        fs = [s.func() for _ in range(nf)]
        s.ints, s.sets = ['g'], ['g', 'h', 'P.at']
        s.nodes, s.loops = [], 0
        s.arr = dict(ARRAYS)
        ticks = []
        for t in range(nt):
            f, ps = s.funcs[t % nf]
            a = []
            for p in ps:
                if p == 'i': a.append(str(s.pick([0, 1, 2, 3, 5, 6, 7, 8, 9, 15, 16, 31, 32, 33, 255, 256, -1, -5, 2147483647, -2147483647, 1073741823])))
                elif p == 'r': a.append(s.pick(['g', 'h', 'P.at', 'P.end']))
                else:
                    x = s.pick({'v': ['G', 'S', 'K'], 'w': ['G', 'S'], 'b': ['B', 'KB'], 'c': ['B']}[p])
                    if s.chance(.4): x += s.pick(['[1:]', '[:4]', '[:5]', '[2:2]', '[:0]', '[3:]'])
                    a.append(x)
            ticks.append(f'case {t}: r = try {f}({", ".join(a)});')
        return HEAD + '\n'.join(fs) + '''
int sum() {
    int s = g * 7 + h * 3 + P.at * 5 + P.end * 11 + len(L) * 13 + count(Node) * 17;
    for (int i = 0; i < 32; i++) { s = s * 31 + try G[i]; }
    for (int i = 0; i < 7; i++) { s = s * 31 + try S[i]; }
    for (int i = 0; i < 256; i++) { s = s * 31 + try B[i]; }
    for (int i = 0; i < len(L); i++) { s = s * 31 + try L[i]; }
    for (Node@ n in Node) { s = s * 31 + try n.v; for (int i = 0; i < 8; i++) { s = s * 31 + try n.a[i]; } }
    return s;
}
void again() {
    for (int i = 0; i < 32; i++) { try G[i] = i * 3 - 5; }
    for (int i = 0; i < 7; i++) { try S[i] = i; }
    for (int i = 0; i < 256; i++) { try B[i] = (byte)(i * 37); }
    try resize(L, 9); for (int i = 0; i < 9; i++) { try L[i] = 9 - i; }
    for (Node@ n in Node) { try free n; }
    one = try new Node; two = try new Node; g = turn % 5; h = turn; P.at = 0; P.end = 9; small = (byte)(turn * 29); kind = GREEN;
}
int run(int t) {
    int r = 0;
    switch (t) {
        ''' + '\n        '.join(ticks) + '''
    }
    return r;
}
void init() {}
void tick() {
    int t = turn / 2;
    if ((turn & 1) == 0) { turn++; try again(); int b = budget_left(); int r = try run(t); print(t, "gives", r, "for", b - budget_left()); }
    else { turn++; print(t, "leaves", try sum()); }
}
'''

def main():
    cb, first, count = os.path.abspath(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
    nt = 48
    top = tempfile.mkdtemp(prefix='cbang-fuzz.')
    def one(seed):
        src = Gen(seed).program(12, nt)
        d = f'{top}/{seed}'
        os.makedirs(d + '/changeable')
        open(d + '/changeable/main.cbang', 'w').write(src)
        out, versions = [], set()
        for prove in ('1', '0', 'test'):
            env = dict(os.environ, CBANG_NO_BACKGROUND_BUILD='1', CBANG_PROVE=prove, CBANG_BUDGET=random.Random(seed).choice(['900', '1100', '3000', '30000']))
            r = subprocess.run([cb, d, '--headless', '--fps', '0', '--ticks', str(2 * nt)], capture_output=True, text=True, env=env, errors='replace')
            versions.update(re.findall(r'\(code \w+\)', r.stderr))
            out.append(r.stdout + '\n--\n' + re.sub(r' \(code \w+\)', '', r.stderr)); rc = r.returncode
            if rc: break
        if rc or len(set(out)) > 1 or len(versions) != 3:
            for i, o in enumerate(out): open(f'{d}/out{i}', 'w').write(o)
            return seed, 'stops: ' + re.sub('/.*/', '', out[-1])[:300] if rc else 'differs' if len(set(out)) > 1 else 'is not three versions', out
        if not os.environ.get('KEEP'): shutil.rmtree(d)
        else: open(f'{d}/out0', 'w').write(out[0])
        return seed, '', out
    bad = 0; n = {}
    with cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '4'))) as x:
        for seed, why, out in x.map(one, range(first, first + count)):
            for w in ('gives', 'OutOfBounds', 'StaleHandle', 'OutOfBudget', 'DivByZero', 'Odd'): n[w] = n.get(w, 0) + out[0].count(w)
            if why:
                bad += 1
                print(f'seed {seed} {why} ({top}/{seed})')
    print(f'{count} programs, {bad} bad;', ', '.join(f'{k} {v}' for k, v in n.items()))
    if not bad and not os.environ.get('KEEP'): shutil.rmtree(top)
    sys.exit(bad > 0)
if __name__ == '__main__': main()
