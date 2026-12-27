#!/usr/bin/env python3
"""prove_fuzz.py CBANG FIRST COUNT [MODES]: random programs, each run with what the compiler takes for certain tested
(CBANG_PROVE=test), with the checks that cannot fail left out (1), and with all of them (0). What they print, the
budget they use and every Error with its line must be the same. See prove_run.py; prove_cases.py goes through the ways to be wrong in turn."""
import os, random, re, sys
import prove_run

# length (0: not known here), may be written, of ints (else bytes)
ARRAYS = {'G': (32, True, True), 'S': (7, True, True), 'B': (256, True, False), 'L': (0, True, True), 'K': (16, False, True), 'KB': (5, False, False)}
CONSTS = [0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 127, 128, 255, 256, -1, -2, -8, 2147483647, -2147483647, 1073741824, 65535]
HEAD = '''
struct Pos { int at; int end; byte k; short w; }
struct Node { int v; int a[8]; byte tag; Node@ next; Pos pos; }
struct Big { int a[4]; Pos p; Node@ h; byte b[8]; int m[2][3]; }
generic(T) T least(T a, T b) { return a < b ? a : b; }
instantiate least(int) as least_i; instantiate least(byte) as least_b; instantiate least(long) as least_l;
generic(T) T pick(const T[] v, int i) { return try v[i]; }
instantiate pick(int) as pick_i; instantiate pick(byte) as pick_b;
generic(T) void put(T[] v, int i, T x) { try v[i] = x; }
instantiate put(int) as put_i; instantiate put(byte) as put_b; instantiate put(Pos) as put_p;
enum Kind { RED, GREEN, BLUE }
error Odd;
const int K[] = { 3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3 };
const byte KB[] = { 0, 4, 1, 3, 2 };
int G[32]; int S[7]; byte B[256]; int L[*]; int g; int h; byte small; Kind kind; Pos P; Node@ one; Node@ two; int turn;
Pos PS[4]; Big big; Big bigs[3]; int M[4][8]; int LM[*][4]; Pos LP[*]; Node@ HN[4]; short SH[8]; sbyte SB[8]; uint U[4]; long LG[4]; bool flag;
const short KH[2][4] = { { 1, 2, 3, 0 }, { 3, -1, 70, 2 } };
const sbyte KS[4] = { 3, 0, -3, 1 };
int bump(int x) { g += x; return x; }
int setg(int x) { int was = g; g = x; return was & 3; }
int setr(int& r, int x) { int was = r; r = x; return was & 3; }
int setrf(int& r, int x) { r = x; if (x > 5) { fail Odd; } return x & 3; }
int setP(int x) { P.at = x; P.end = x + 3; return 0; }
int setpos(Pos& p, int x) { p.at = x; return p.end; }
Pos mkpos(int x) { Pos p; p.at = x; p.end = x + 2; p.k = (byte)x; p.w = (short)x; return p; }
int posat(Pos p) { p.at++; return p.at; }
int cposat(const Pos& p) { return p.at + p.end; }
int grow(int n) { try resize(L, n & 15); return len(L); }
int kill(Node@ n) { try free n; return 1; }
int renew() { try free one; one = try new Node; return 1; }
int unset(Node@& n) { n = null; return 0; }
int other(Node@& n) { n = two; return 0; }
depth(12) int down(int& r, int n) { if (n <= 0) { return r; } r += n; return try down(r, n - 1); }
module Mod { int own; pub int seen; pub int add(int x) { own += x; seen = own; return own & 7; } pub int reset() { own = 0; seen = 0; return 0; } }
registry Ways { int way(int x); }
module WayA : Ways(1) { int way(int x) { g = x; return x & 3; } }
module WayB : Ways(2) { int way(int x) { P.at += x; return 1; } }
task prep { step a { h++; } each b(i, 16, 5) { try S[i & 3] += i; if (i == 7) { g++; } } await c { return h > 1; } }
'''

class Gen:
    def __init__(s, seed):
        s.r = random.Random(seed); s.funcs = []; s.n = 0; s.tame = s.r.random(); s.more = []
    def name(s, p='x'): s.n += 1; return f'{p}{s.n}'
    def pick(s, l): return s.r.choice(l)
    def chance(s, p): return s.r.random() < p

    # ---- what is in scope: ints (readable), sets (writable ints), arrays {name: (length text, writable, wide)}
    def atom(s):
        k = s.r.random()
        if k > .96: return s.pick(['P.end', 'big.p.at', 'PS[1].at', 'M[1][2]', '(int)SH[3]', '(int)SB[2]', 'big.a[1]', 'big.m[1][2]', '(int)KS[g & 3]', '(int)KH[1][g & 3]', 'Mod::seen', '(int)U[1]', '(int)kind', 'len(LM)', 'len(LP)', '(flag ? 1 : 2)', 'len(M[1])', '(int)LG[g & 3]'] + s.more)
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
        if k < .985: return s.fx(d)
        return f'({a} {s.pick(["+", "-", "*", "|", "^", "&"])} {s.e(d - 1)})'
    def fx(s, d=1):                      # an int expression that changes something while it is worked out
        x = s.e(0)
        l = [f'(try setg({x}))', f'(try setr({s.lv()}, {x}))', f'(setrf({s.lv()}, {x}) catch {s.atom()})', f'(try bump({x}))', f'(try setP({x}))', f'(try setpos({s.pos()}, {x}))', f'(try grow({x}))', '(try renew())', f'(kill({s.hand()}) catch 0)',
             f'(try unset({s.hvar()}))', f'(try other({s.hvar()}))', f'(try down({s.lv()}, {s.pick([1, 2, 3])}))', f'(try least_i({x}, {s.atom()}))', f'(pick_i({s.view(True)}, {x}) catch {s.atom()})', f'(int)(pick_b(B, {x}) catch 3)', f'(try Mod::add({x}))',
             f'(Ways::way({x}, {s.atom()}) catch 2)', f'(try mkpos({x})).at', f'(try posat({s.posv()}))', f'(try cposat({s.pos()}))', f'({s.hand()}.v catch {s.atom()})', f'({s.read()} catch {s.atom()})', f'(copy({s.view(True, True)}, {s.view(True)}))', f'(copy({s.view(True, True)}, {s.e(0)}, {s.view(True)}, {s.e(0)}, {s.e(0)}))']
        if s.funcs and s.chance(.4):
            c = s.callee(); return f'({c} catch {s.atom()})' if s.chance(.5) else f'(try {c})'
        return s.pick(l)
    def lv(s): return s.pick(s.sets) if s.chance(.6) else s.pick(['g', 'h', 'P.at', 'P.end', 'big.p.at', 'PS[1].at', 'big.a[2]', 'M[2][3]', 'G[3]', 'S[1]', 'L[2]', 'one.v', 'one.a[2]', 'LP[0].at'])
    def pos(s): return s.pick(['P', 'big.p', 'PS[2]', 'PS[g & 3]', 'LP[0]'] + s.ps * 2)
    def posv(s): return s.pick(['P', 'big.p', 'PS[2]', 'PS[g & 3]', f'bigs[{s.pick([0, 1, 2])}].p'] + s.ps * 2)
    def hvar(s): return s.pick(['one', 'two', 'HN[1]', 'big.h'] + [n for n in s.nodes if n not in s.fixed])
    def hand(s): return s.pick(['one', 'two', 'HN[2]', 'big.h'] + s.nodes * 3)
    def view(s, wide, write=False):
        l = [a for a in s.arr if a != 'L' and s.arr[a][2] == wide and (s.arr[a][1] or not write)]
        if wide: l += ['M[1]', 'M[g & 3]', 'big.a', 'big.m[1]', 'bigs[1].a', 'LM[0]', 'one.a']
        else: l += ['big.b']
        a = s.pick(l)
        if s.chance(.3): a += s.pick([f'[{s.small()}:]', f'[:{s.e(0)}]', f'[{s.small()}:{s.e(0)}]', f'[{s.e(0)}:{s.e(0)}]'])
        return a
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
        fixed = re.sub(r'len\([^)]*\)|\((int|byte|short)\)|max|min|popcount|clz|ctz|uint|long', '', i)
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
        ints, sets, arr, more = list(s.ints), list(s.sets), dict(s.arr), (s.nodes, s.ps, s.typed)
        out = []
        for _ in range(n or s.r.randint(1, 4)): out.append(s.stmt(d))
        s.ints, s.sets, s.arr = ints, sets, arr; s.nodes, s.ps, s.typed = more
        return '{\n' + '\n'.join(out) + '\n}'
    def stmt(s, d):
        if s.chance(.22): return s.also(d)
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
            a = s.pick(s.arr_bytes()); f = s.pick([f'find({a}, {s.e(1)})', f'find({a}, {s.e(1)}, {s.e(1)})', f'find({a}, KB[1:3])', f'find({a}, KB[2:2], {s.e(1)})', f'find({a}, "I")', f'find_any({a}, KB, {s.e(1)})', f'skip({a}, KB)', f'skip({a}, "%Jo&K", {s.e(1)})', f'count({a}, {s.e(1)})', f'compare({a}, KB)'])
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
    def ei(s, d):                         # not a constant: one outside of an array is refused
        x = s.e(d); return x if re.search('[a-zA-Z]', re.sub(r'len\([^)]*\)|\((int|byte|short)\)|max|min|popcount|clz|ctz|uint|long', '', x)) else f'(g & 0) + {x}'
    def also(s, d):
        k = s.r.random(); x = s.ei(1)
        if k < .08:
            n = s.name('n'); r = f'Node@ {n} = {s.pick(["one", "two", "HN[g & 3]", "big.h", "try new Node", "try one.next"] + s.nodes)};'
            s.nodes = s.nodes + [n]; return r
        if k < .13:
            n = s.name('p'); r = f'Pos {n}' + s.pick([';', ' = P;', ' = PS[g & 3];', f' = try mkpos({x});', ' = big.p;']); s.ps = s.ps + [n]; s.sets = s.sets + [n + '.at', n + '.end']; s.ints = s.ints + [n + '.at', n + '.end', f'(int){n}.k']; return r
        if k < .18:
            t = s.pick(['byte', 'sbyte', 'short', 'ushort', 'uint', 'long', 'ulong']); n = s.name('z'); r = f'{t} {n} = ({t})({x});'
            s.ints = s.ints + [f'(int){n}']; s.typed = s.typed + [(n, t)]; return r
        if k < .27 and s.typed or k < .19:
            n, t = s.pick(s.typed or [('small', 'byte'), ('SH[2]', 'short'), ('P.k', 'byte')])
            return s.pick([f'{n}++;', f'{n}--;', f'{n} += ({t})({x});', f'{n} -= ({t})({x});', f'{n} = ({t})({x});', f'{n} *= ({t})3;', f'{n} <<= ({t})1;', f'{n} >>= ({t})1;', f'{n} ^= ({t})({x});'])
        if k < .33: return s.pick([f'P = {s.posv()};', f'{s.pos()} = {s.posv()};', f'big = bigs[1];', f'bigs[g & 1] = big;', f'big.p = {s.posv()};', f'P = try mkpos({x});', f'try {s.pos()}.at = {x};', f'copy(PS, 1, PS, {s.e(0)}, {s.e(0)});', 'fill(PS, P);', f'try put_p(PS, {x}, {s.posv()});', f'try LP[{s.ei(1)}].end = {x};', f'try push(LP, {s.posv()});', f'try resize(LP, {x} & 3);', 'big.p.at++;']).replace('LP[0] =', 'try LP[0] =')
        if k < .43: return s.pick([f'try copy({s.view(True, True)}, {s.view(True)});', f'try copy({s.view(True, True)}, {x}, {s.view(True)}, {s.e(0)}, {s.e(1)});', f'try fill({s.view(True, True)}, {x});', f'try fill({s.view(True, True)}, {x}, {s.e(0)}, {s.e(0)});', f'try copy({s.view(False, True)}, {s.view(False)});', f'try copy({s.view(False, True)}, {x}, {s.view(False)}, {s.fx()}, {s.e(0)});', f'try fill({s.view(False, True)}, (byte)({x}));'])
        if k < .51: return s.pick([f'try M[{x}][{s.ei(1)}] = {s.e(0)};', f'try M[{s.ei(1)}][{s.fx()}] += {s.e(0)};', f'try {s.lv()} = M[{x} & 3][{s.ei(1)}];', f'try LM[{x}][{s.ei(1)}] = 2;', f'try resize(LM, {x} & 3);', f'try big.m[{x}][{s.ei(0)}]++;', f'try bigs[{x}].a[{s.ei(1)}] -= {s.e(0)};', f'try {s.lv()} = bigs[{x}].m[1][{s.ei(1)}];', f'try SH[{x}] = (short)({s.e(1)});', f'try U[{x}] += (uint)({s.e(0)});', f'try {s.lv()} = (int)SB[{x}] + (int)(try KH[{s.ei(0)}][{s.ei(1)}]);', f'try LG[{x}] = (long)({s.e(1)}) * 5L;', f'try G[(int)LG[{s.e(0)} & 3]] = 1;', f'try S[(int)KS[{x} & 3]]++;', f'try S[K[{x} & 15] & 3] = 9;'])
        if k < .62 and s.loops == 0 or k < .55:
            return s.pick([f'g += {s.fx()};', f'try G[{s.fx()}] = {s.fx()};', f'try {s.read2()} = {s.fx()};', f'{s.lv0()} = {s.fx()} + {s.e(1)};', f'{s.lv0()} = {s.e(1)} * {s.fx()};', f'{s.lv0()} = min({s.fx()}, {s.e(0)});', f'print({s.fx()}, {s.e(0)});', f'if ({s.fx()} == {s.atom()}) {{ {s.lv0()} = {s.e(0)}; }}', f'{s.lv0()} = {s.cond(0)} ? {s.fx()} : {s.e(0)};', f'if ({s.cond(0)} && {s.fx()} > 0 && {s.cond(0)}) {{ h++; }}'])
        if k < .70:
            o = s.hand()
            return s.pick([f'try {o}.a[{x}] = {s.e(0)};', f'try {o}.pos.at++;', f'try {o}.pos = {s.posv()};', f'try {o}.next = {s.hand()};', f'try {s.hvar()} = {o};', f'try {o}.tag += 7;', f'{s.lv0()} = {o}.a[{x}] catch {s.atom()};', f'try fill({o}.a, {x});', f'HN[g & 3] = try new Node;', f'if (alive({o})) {{ {s.block(0, 1)} try {o}.v++; }}', f'try setpos({o}.pos, {x});', f'for (Node@ q{s.n} in Node) {{ if (try q{s.n}.v > 3) {{ try free q{s.n}; }} }}', f'{s.hvar()} = null;'])
        if k < .74 and s.loops < 2:
            n = s.name('j'); a = s.pick(['G', 'G', 'M', 'SH']); caps = [i for i in s.ints if '.' not in i] or ['g']
            y = s.pick(caps); 
            if a == 'M': return f'parallel for (int {n} = {s.pick(["0", "1", s.e(0)])}; {n} < {s.pick(["4", "len(M)", s.e(0), s.fx()])}; {n}++) {{ for (int {n}k = 0; {n}k < 8; {n}k++) {{ if ({n}k == {y}) {{ continue; }} try M[{n}][{n}k] = {n} + {y}; }} }}'
            if a == 'SH': return f'parallel for (int {n} = 0; {n} < {s.pick(["8", "9", "len(SH)", s.e(0)])}; {n}++) {{ if ({n} >= len(SH)) {{ continue; }} try SH[{n}] = (short)({y} + S[{n} & 3]); }}'
            return f'parallel for (int {n} = {s.pick(["0", "2", s.e(0)])}; {n} < {s.pick(["32", "len(G)", s.e(0), s.fx(), "31"])}; {n}++) {{ int t{n} = {s.pick([y, f"{n} & 7", "S[2]"])}; if (t{n} < 0 || t{n} >= len(S)) {{ {s.pick(["continue;", f"t{n} = 0;", "fail Odd;"])} }} try G[{n}] {s.pick(["=", "+="])} S[t{n}] + {y}; }}'
        if k < .76: n = s.name('q'); return f'parallel for (Node@ {n} in Node) {{ if (try {n}.v > {s.e(0)}) {{ try {n}.v = {s.pick(["3", f"try {n}.a[2]"])}; }} try {n}.a[try {n}.v & 7]++; }}'
        if k < .84 and s.funcs:
            c = s.callee(); v = s.lv0()
            return s.pick([f'{c} catch {{ {v} = {s.e(0)}; }}', f'{c} catch (e{s.n}) {{ if (e{s.n} == Odd) {{ {v}++; }} else {{ fail e{s.n}; }} }}', f'{v} = {c} catch {{ {v}--; }}'])
        if k < .92 and s.unsafe:
            n = s.name('u'); v = s.pick(s.sets + ['g', 'h', 'P.at', 'P.end', 'big.p.at', 'G[3]', 'M[1][1]'])
            t = s.pick([f'unsafe {{ int* {n} = &{v}; *{n} = {x}; }}', f'unsafe {{ int* {n} = &{v}; {s.lv0()} = {s.e(0)}; *{n} += 3; {s.lv0()} += *{n}; }}', f'unsafe {{ poke(&{v}, {x}); }}', f'unsafe {{ G[{x} & 31] = {s.e(0)}; }}', f'unsafe {{ Pos* {n} = &{s.pick(["P", "big.p", "PS[2]"] + s.ps)}; {n}.at = {x}; {n}.end--; }}', f'unsafe {{ int* {n} = S; {n}[{x} & 3] = {s.e(0)}; }}', 'unsafe { pokeg(); }', f'unsafe {{ int** {n}q; int* {n} = &{v}; {n}q = &{n}; **{n}q = {x}; }}', f'unsafe {{ g = {x}; }}', f'unsafe {{ for (int {n} = 0; {n} < 7; {n}++) {{ S[{n}] += {s.e(0)}; }} }}'])
            return f'unsafe {{ poke(&{v}, 3); }}' if re.search(r'\[[^\[\]?]*:[^\[\]]*\]', t) else t       # a part out of order is not checked there, and then all is lost
        if k < .95: return f'if (budget_left() < {s.pick([5, 50, 300])}) {{ {s.lv0()} = {s.e(0)}; }}'
        return s.pick(['try prep();', 'try prep_reset();', f'kind = {s.pick(["RED", "GREEN", "BLUE"])};', f'flag = {s.cond(0)};', f'try Mod::add({x});', f'switch (kind) {{ case RED: {s.lv0()}++; case GREEN, BLUE: {s.lv0()} = 2; }}', f'print({x});'])
    def lv0(s): return s.pick(s.sets) if s.chance(.7) else s.pick(['g', 'h', 'P.at', 'P.end', 'big.p.at'])
    def read2(s): return f'G[{s.ei(1)}]'
    def callee(s):
        f, ps = s.pick(s.funcs)
        a = []
        for p in ps:
            if p == 'i': a.append(s.e(1) if s.chance(.93) else s.fx())
            elif p == 'r': a.append(s.lv())
            elif p == 'n': a.append(s.hand())
            elif p == 'm': a.append(s.hvar())
            elif p == 'p': a.append(s.pos())
            elif p == 'P': a.append(s.posv())
            else: a.append(s.view(p in 'vw', p in 'wc'))
        return f'{f}({", ".join(a)})'
    def arr_bytes(s): return [a for a in s.arr if not s.arr[a][2]]
    def node(s):
        o = s.pick(['one', 'two'] + s.nodes)
        return s.pick([f'try {o}.v += {s.e(1)};', f'try {o}.a[{s.e(1)} & 7] = {s.e(1)};', f'try {o}.a[(g & 0) + {s.e(1)}] += {o}.v;', f'try g = {o}.a[{s.e(1)} & 7];',
                       f'if (alive({o})) {{ try {o}.v = {s.atom()}; g += try {o}.v; }}', f'if ({s.cond(0)}) {{ try free {o}; }}', f'try free {o};',
                       'one = try new Node;', 'two = one;', 'two = try new Node;', f'one.v = 1 catch {{ g++; }}'])
    def call(s):
        c = s.callee()
        return f'{s.place()} = {c} catch {s.atom()};' if s.chance(.35) else f'{s.place()} = try {c};'
    def loop(s, d):
        ints, sets = list(s.ints), list(s.sets)
        s.loops += 1
        k = s.r.random(); v = s.name('i')
        end = f'len({s.pick(list(s.arr))})' if s.chance(.6) else s.atom()
        if s.chance(.25): end += f' - {s.pick([1, 2, 3, 4])}'
        if s.chance(.1): end += f' + 1'
        by = s.pick([1, 1, 1, 1, 1, 2, 3, 4, 5, 6, 7])
        step = f'{v}++' if by == 1 else f'{v} += {by}'
        t = s.pick(['int'] * 9 + ['long', 'short', 'uint', 'byte', 'sbyte', 'ushort', 'ulong']) if k < .5 else 'int'
        first = s.pick(['0', '0', '0', '0', '1', s.atom()])
        s.ints.append(v if t in ('int', 'short') else f'(int){v}')
        if t == 'int' and s.chance(.15): s.sets.append(v)
        if t[0] == 'u' or s.chance(.2) and t != 'int': end = f'({t})({end})'
        if t != 'int': step = f'{v}++' if by == 1 else f'{v} += ({t}){by}'
        if s.chance(.05) and t == 'int': end = s.fx()
        elif s.chance(.05) and t == 'int': end = f'len(try {s.view(True)})'
        elif s.chance(.05) and t == 'int': end = f'min({s.e(0)}, {end})'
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
            r = f'for (Node@ {v}n in Node) ' + s.each(v + 'n', d)
            r = f'int {v} = 0; ' + r
        s.loops -= 1
        s.ints, s.sets = ints, sets
        return '{ ' + r + ' }' if not r.startswith('for') else r
    def each(s, v, d):
        was = s.nodes, s.fixed
        s.nodes, s.fixed = s.nodes + [v], s.fixed + [v]
        b = s.block(d - 1); s.nodes, s.fixed = was
        return b
    def func(s):
        f = s.name('f'); ps = [s.pick('iiiirrrvvwwbbcnmpP') for _ in range(s.r.randint(1, 5))]
        s.ints, s.sets, s.nodes, s.loops = ['g', 'h', 'P.at', '(int)small', 'P.end'], [], [], 0
        s.ps, s.typed, s.fixed, s.more = [], [], [], []
        s.arr = dict(ARRAYS)
        l = []
        for p in ps:
            v = s.name({'i': 'a', 'r': 'r', 'P': 'pv'}.get(p, p))
            if p == 'i': l.append(f'int {v}'); s.ints.append(v); s.sets.append(v)
            elif p == 'r': l.append(f'int& {v}'); s.ints.append(v); s.sets.append(v)
            elif p in 'nm': l.append(f'Node@{"&" if p == "m" else ""} {v}'); s.nodes.append(v)
            elif p in 'pP': l.append(f'Pos{"&" if p == "p" else ""} {v}'); s.ps.append(v); s.ints += [v + '.at', v + '.end']; s.sets += [v + '.at', v + '.end']
            else:
                l.append({'v': 'const int[]', 'w': 'int[]', 'b': 'const byte[]', 'c': 'byte[]'}[p] + f' {v}')
                s.arr[v] = (0, p in 'wc', p in 'vw')
        s.sets.append('o'); s.ints.append('o')
        b = s.block(3, s.r.randint(3, 7))
        kind = ''
        k = s.r.random()
        if k < .08:
            kind = 'inline '
        elif k < .2 and 'i' in ps:              # calls itself with one less
            kind = f'depth({s.pick([3, 6, 20])}) '
            a = [re.sub(r'.* ', '', x) for x in l]; at = ps.index('i'); a0 = a[at]; a[at] = f'{a0} - 1'
            b = '{\n' + f'if ({a0} > 0 && {a0} < 40) {{ o {s.pick(["=", "+="])} {f}({", ".join(a)}) catch {s.atom()}; }}\n' + b[1:] if s.chance(.5) else b[:-1] + f'if ({a0} > 0) {{ o = try {f}({", ".join(a)}); }}\n}}'
        s.funcs.append((f, ps))
        return f'{kind}int {f}({", ".join(l)}) {{\nint o = 0;\n{b[1:-1]}\nreturn o;\n}}'.replace('\n', ' ')
    def cases(s, n):
        out = []
        for _ in range(n):
            text = s.func(); f, ps = s.funcs[-1]
            a = []
            for p in ps:
                if p == 'i': a.append(f'try ARG[(KK * {s.pick([1, 3, 5, 7])} + {s.r.randrange(24)}) % 24]')
                elif p == 'r': a.append(s.pick(['g', 'h', 'P.at', 'P.end', 'G[3]', 'L[2]', 'one.v', 'big.a[1]', 'M[1][1]', 'PS[1].end', 'one.pos.at', 'LP[0].at']))
                elif p in 'nm': a.append(s.pick(['one', 'two', 'HN[1]', 'big.h']))
                elif p in 'pP': a.append(s.pick(['P', 'big.p', 'PS[1]', 'LP[0]', 'one.pos']))
                else: a.append(s.pick({'v': ['G', 'S', 'K', 'M[1]', 'big.a', 'one.a'], 'w': ['G', 'S', 'M[2]', 'one.a', 'big.a'], 'b': ['B', 'KB', 'big.b'], 'c': ['B', 'big.b']}[p]) + (s.pick(['[1:]', '[:4]', '[2:2]', '[:0]', '[3:]']) if s.chance(.3) else ''))
            out.append(prove_run.Case(f'seed {s.seed} {f}', text, f'try {f}({", ".join(a)})', s.unsafe))
        return out

def program(cases, runs):
    lines = (HEAD + ('unsafe void poke(int* p, int x) { *p = x; } unsafe void pokeg() { int* p = &g; *p = h; P.end++; }\n' if cases[0].unsafe else '') + """
const int ARG[24] = { 0, 1, 2, 3, 5, 6, 7, 8, 9, 15, 16, 31, 32, 33, 255, 256, -1, -5, 2147483647, -2147483647, 1073741823, 4, 60, -2 };
int KK;
int sum() {
    int s = g * 7 + h * 3 + P.at * 5 + P.end * 11 + len(L) * 13 + count(Node) * 17 + big.p.at + Mod::seen + (int)small;
    for (int i = 0; i < 32; i++) { s = s * 31 + try G[i]; }
    for (int i = 0; i < 7; i++) { s = s * 31 + try S[i]; }
    for (int i = 0; i < 256; i++) { s = s * 31 + (int)(try B[i]); }
    for (int i = 0; i < len(L); i++) { s = s * 31 + try L[i]; }
    for (int i = 0; i < 4; i++) { s = s * 31 + (try PS[i].at) + try big.a[i]; for (int j = 0; j < 8; j++) { s = s * 31 + (try M[i][j]) + (int)(try SH[j]); } }
    for (int i = 0; i < len(LP); i++) { s = s * 31 + try LP[i].at; }
    for (int i = 0; i < len(LM); i++) { for (int j = 0; j < 4; j++) { s = s * 31 + try LM[i][j]; } }
    for (Node@ n in Node) { s = s * 31 + try n.v; s += try n.pos.at; for (int i = 0; i < 8; i++) { s = s * 31 + try n.a[i]; } }
    return s;
}
void again() {
    for (int i = 0; i < 32; i++) { try G[i] = i * 3 - 5; }
    for (int i = 0; i < 7; i++) { try S[i] = i; }
    for (int i = 0; i < 256; i++) { try B[i] = (byte)(i * 37); }
    try resize(L, 9); for (int i = 0; i < 9; i++) { try L[i] = 9 - i; }
    for (Node@ n in Node) { try free n; }
    one = try new Node; two = try new Node; try one.next = two; for (int i = 0; i < 4; i++) { try HN[i] = new Node; Pos z; z.at = i; z.end = i + 3; try PS[i] = z; for (int j = 0; j < 8; j++) { try M[i][j] = i + j; try SH[j] = (short)j; } }
    Big z; big = z; bigs[0] = z; bigs[1] = z; bigs[2] = z; big.h = one; big.a[1] = 2; big.p.at = 1; big.p.end = 3; bigs[1].a[2] = 3; P = big.p;
    try resize(LP, 0); try push(LP, P); try push(LP, P); try resize(LM, 0); try resize(LM, 2); for (int i = 0; i < 4; i++) { try SB[i] = (sbyte)i; try U[i] = (uint)i; try LG[i] = (long)i; }
    g = turn % 5; h = turn; P.at = 0; P.end = 9; small = (byte)(turn * 29); kind = GREEN; flag = false; try Mod::reset(); try prep_reset();
}
void spend(int n) { for (int i = 0; i < n; i++) { h++; } }
""").split('\n')
    at = len(lines) + 1
    lines += [c.text for c in cases]
    lines += ['int run(int t) {', 'switch (t) {'] + [f'case {i}: return {c.call};' for i, c in enumerate(cases)] + ['default: return 0; }', '}',
        'const int HAVE[] = { 5000, 300, 40, 9, 2000, 1000, 120, 20, 3, 4000 };', 'void init() {}', 'void tick() {', f'int t = turn / 3 / {runs}; KK = turn / 3 % {runs}; int part = turn % 3; turn++;',
        'if (part == 0) { try again(); } else if (part == 1) { try spend(budget_left() - (try HAVE[KK % 10])); h = KK; int b = budget_left(); int r = try run(t); print(t, KK, "gives", r, "for", b - budget_left()); } else { print(t, KK, "leaves", try sum()); }', '}']
    return '\n'.join(lines), at, at + len(cases) + 2, 3 * runs * len(cases)

def make(seed, n=14):
    s = Gen(seed); s.seed = seed; s.unsafe = seed % 4 == 3
    return s.cases(n)

if __name__ == '__main__':
    first, count = int(sys.argv[2]), int(sys.argv[3])
    prove_run.run_programs(sys.argv[1], [make(seed) for seed in range(first, first + count)], program, sys.argv[4:] or ['test', '1', '0'], runs=20)
