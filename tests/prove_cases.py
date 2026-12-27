#!/usr/bin/env python3
"""prove_cases.py CBANG SEED COUNT [MODES]: every kind of place x every way to change it x where that happens, with a
few of the ways to learn something of the place before and to rely on it after (chosen by SEED). COUNT: how many of
those for each. The functions are put together into programs, run as prove_fuzz.py runs its own.
KIND=name: only places whose name starts so.
KIND=loop, KIND=bits, KIND=calls, KIND=tick: COUNT loops, or loops over bits (compare compilers: modes 1:gcc 0:gcc0), or groups of functions that call each other, or ticks with phases."""
import os, random, re, sys
import prove_run

HEAD = '''
struct In { int x; int pad; }
struct O { int x; int v; int a[4]; In sub; O@ next; }
struct S { int x; byte b; In sub; int a[4]; O@ h; }
struct D1 { int x; } struct D2 { D1 d; } struct D3 { D2 d; } struct D4 { D3 d; } struct D5 { D4 d; int y; }
enum Kind { RED, GREEN, BLUE }
error Odd;
const int K[] = { 3, 1, 0, 2 };
const int KL[6] = { 3, 1, 2 };
const int KM[3][4] = { { 1, 2, 3, 1 }, { 2, 3 } };
const byte KB[] = { 3, 1, 0, 2, 200 };
const sbyte KS[] = { 3, 1, 0, -2 };
int N; int T; int sink; int last_; int TI[8];
int gx; byte gb; sbyte gsb; short gs; ushort gus; uint gu; long gl; ulong gul; bool flag; Kind kind;
S P; S Q; S PA[3]; D5 deep;
int GA[6]; int A[4]; int M[4][4]; byte BB[16]; int L[*]; S LS[*]; int LM[*][4]; O@ H; O@ H2; O@ HA[3];
int bump(int v) { sink += v; return 0; }
int odd(int v) { if (v == 0) { fail Odd; } return 0; }
int fails(int v) { fail Odd; }
int two(int a, int b) { return a * 3 + b; }
int sum1(const int[] v) { int s = 0; for (int i = 0; i < len(v); i++) { s = s * 3 + try v[i]; } return s; }
int first(const int[] v) { return try v[0]; }
int put1(int[] v) { try v[0] = 5; return len(v); }
int setr(int& r) { r = N; return 0; }
int setr2(int& r) { return 0 * try setr(r); }
int setrf(int& r) { r = N; fail Odd; }
int setrif(int& r) { if (N > 3) { r = N; } return 0; }
depth(20) int setrd(int& r, int d) { if (d > 0) { return try setrd(r, d - 1); } r = N; return 0; }
inline int setri(int& r) { r = N; return 0; }
int two_r(int& a, int& b) { a = 2; b = N; return 0; }
int swapr(int& a, int& b) { int t = a; a = b; b = t; return 0; }
int setb(byte& r) { r = (byte)N; return 0; }
int sets(S& s) { s.x = N; return 0; }
int setsall(S& s) { S t; t.x = N; t.sub.x = N; s = t; return 0; }
int setsin(S& s) { s.sub.x = N; return 0; }
int setin(In& i) { i.x = N; return 0; }
int seto(O@ p) { try p.x = N; return 0; }
int setv(int[] v) { for (int i = 0; i < len(v); i++) { try v[i] = N; } return 0; }
int setv1(int[] v) { try v[1] = N; return 0; }
S mks() { S t; t.x = N; t.sub.x = N; return t; }
int retn() { return N; }
int mgx() { gx = N; return 0; }
int mgx2() { return try mgx(); }
int mgxf() { gx = N; fail Odd; }
depth(9) int mgxd(int d) { if (d > 0) { return try mgxd(d - 1); } gx = N; return 0; }
int mgb() { gb = (byte)N; return 0; }
int mP() { P = Q; return 0; }
int mPx() { P.x = N; return 0; }
int mPin() { P.sub = Q.sub; return 0; }
int mPinx() { P.sub.x = N; return 0; }
int mPA() { PA[1].x = N; return 0; }
int mPAall() { PA[1] = Q; return 0; }
int mGA() { GA[1] = N; return 0; }
int mGAf() { fill(GA, N); return 0; }
int mGAp() { parallel for (int i = 0; i < 6; i++) { try GA[i] = N; } return 0; }
int mGAc() { int t[6]; for (int i = 0; i < 6; i++) { try t[i] = N; } copy(GA, t); return 0; }
int mH() { try H.x = N; return 0; }
int mHp() { parallel for (O@ e in O) { try e.x = N; } return 0; }
int mHnew() { try free H; H = try new O; try H.x = N; return 0; }
O@ whoH() { return H; }
int mnew() { O@ z = try new O; return 0; }
int mnew2() { return try mnew(); }
int mHfree() { try free H; return 0; }
int mHset() { H = H2; return 0; }
int mHnull() { H = null; return 0; }
int mHall() { for (O@ e in O) { try free e; } return 0; }
int mHthru(O@ p) { try free p; return 0; }
int mHref(O@& p) { p = null; return 0; }
int mHref2(O@& p) { p = H2; return 0; }
int mHstale(O@& p) { O@ q = try new O; try free q; p = q; return 0; }
int mL0() { try resize(L, 0); return 0; }
int mLn() { try resize(L, N & 7); return 0; }
int mL05() { try resize(L, 0); try resize(L, 5); return 0; }
int mLp() { try push(L, N); return 0; }
int mLs(int n) { try resize(L, n); return 0; }
int mL2() { if (len(L) > 2) { try L[2] = N; } return 0; }
int mLS0() { try resize(LS, 0); return 0; }
int mLSx() { try LS[1].x = N; return 0; }
int mLS05() { try resize(LS, 0); try resize(LS, 3); return 0; }
int meverything() { gx = N; P = Q; GA[1] = N; try resize(L, 0); try resize(LS, 0); for (O@ e in O) { try e.x = N; try free e; } return 0; }
'''
prove_run.beside = {'side.h': '''
#include <stddef.h>
typedef struct Pair { int n; int m; } Pair;
extern int cg; extern Pair cpair; extern int ctab[4];
void c_keep(int *p); void c_poke(int v); void c_poke1(int v); void c_back(int (*f)(int), int v); int c_ask(int v); Pair *c_pair(void); void c_pair_set(int v); int cb_set(int v); int cb_gives(int v); int cb_view(const int *p, size_t n); int c_view(int n);
''', 'side.c': '''
#include <stddef.h>
#include "side.h"
int cg = 2; Pair cpair = { 2, 2 }; int ctab[4] = { 1, 1, 1, 1 };
static int *kept; static int data[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
void c_keep(int *p) { kept = p; }
void c_poke(int v) { *kept = v; }
void c_poke1(int v) { kept[1] = v; }
void c_back(int (*f)(int), int v) { f(v); }
int c_ask(int v) { return cb_gives(v); }
Pair *c_pair(void) { return &cpair; }
void c_pair_set(int v) { cpair.n = v; cb_set(v); }
int c_view(int n) { return cb_view(data, (size_t)(n < 0 ? 0 : n > 8 ? 8 : n)); }
'''}
UNSAFE = '''
include "side.h";
main export int cb_set(int v) else -1 { gx = v; P.x = v; GA[1] = v; return v; }
main export int cb_free(int v) else -1 { try free H; return v; }
export int cb_gives(int v) else 77 { if (v < 0) { fail Odd; } return v & 3; }
export int cb_view(const int[] v) else 7 { int s = 0; for (int i = 0; i < len(v); i++) { s += try v[i]; } if (len(v) > 3) { s += try v[3]; } return s; }
int csafe() { unsafe { c_poke(N); } return 0; }
int csafe1() { unsafe { c_poke1(N); } return 0; }
int csafeset() { unsafe { c_pair_set(N); } return 0; }
int csafefree() { unsafe { c_back(cb_free, N); } return 0; }
unsafe int up(int* p) { *p = N; return 0; }
unsafe int upg() { int* p = &gx; *p = N; return 0; }
unsafe int upgd() { gx = N; return 0; }
unsafe void ups(S* p) { p.x = N; p.sub.x = N; }
unsafe int upga() { int* p = GA; p[1] = N; return 0; }
unsafe int upo(O@ h) { int* p = &h.x; *p = N; return 0; }
int uo() { unsafe { upg(); } return 0; }
int* GP; S* GSP; In* GIP; O@* GOP; int** GPP;
unsafe int wgp() { *GP = N; return 0; }
unsafe int wgpp() { **GPP = N; return 0; }
int ws() { unsafe { *GP = N; } return 0; }
int wsv1() { int o = 0; unsafe { o = setv(view(GP, 1)) catch 0; } return o; }
int ws1() { unsafe { GP[1] = N; } return 0; }
int ws2() { return try ws() + try ws(); }
int wsp() { unsafe { GSP.x = N; GSP.sub.x = N; } return 0; }
int wsa() { unsafe { *GSP = Q; } return 0; }
int wsi() { unsafe { GIP.x = N; } return 0; }
int wsv() { int o = 0; unsafe { o = setv(view(GP, 4)) catch 0; } return o; }
int wso() { unsafe { *GOP = null; } return 0; }
int wsf() { O@ h; unsafe { h = *GOP; } try free h; return 0; }
int wslp() { parallel for (int i = 0; i < 1; i++) { unsafe { *GP = N; } } return 0; }
unsafe void keep(int* p) { GP = p; }
unsafe void keepv(int[] v) { GP = &v[0]; }
'''
AGAIN = '''
void again() {
    gx = 2; gb = 2b_; gsb = 2b_; gs = 2b_; gus = 2b_; gu = 2u; gl = 2L; gul = 2uL; flag = T == 1; kind = BLUE; sink = 0;
    S z; P = z; Q = z; P.x = 2; P.sub.x = 2; P.b = 2b_; Q.x = N; Q.sub.x = N; PA[0] = z; PA[1] = P; PA[2] = Q;
    deep.d.d.d.d.x = 2; deep.y = 2;
    for (int i = 0; i < 6; i++) { try GA[i] = 2; } for (int i = 0; i < 4; i++) { try A[i] = i; for (int j = 0; j < 4; j++) { try M[i][j] = i * j; } }
    for (int i = 0; i < 16; i++) { try BB[i] = (byte)(i * 37 + 1); }
    try resize(L, 0); for (int i = 0; i < 5; i++) { try push(L, 2); }
    try resize(LS, 0); try push(LS, P); try push(LS, P); try resize(LM, 0); try resize(LM, 3);
    for (O@ e in O) { try free e; }
    H = try new O; H2 = try new O; try H.x = 2; try H2.x = 2; try H.v = 1; try H2.v = 2; for (int i = 0; i < 3; i++) { try HA[i] = new O; try HA[i].x = 2; }
    P.h = H;
}
int state() {
    int s = gx * 7 + (int)gb * 3 + P.x * 5 + P.sub.x * 11 + len(L) * 13 + len(LS) + count(O) * 17 + sink;
    for (int i = 0; i < 6; i++) { s = s * 31 + try GA[i]; } for (int i = 0; i < 4; i++) { s = s * 31 + try A[i]; for (int j = 0; j < 4; j++) { s = s * 31 + try M[i][j]; } }
    for (int i = 0; i < 16; i++) { s = s * 31 + (int)(try BB[i]); } for (int i = 0; i < len(L); i++) { s = s * 31 + try L[i]; }
    for (O@ e in O) { s = s * 31 + try e.x; s += try e.v; }
    return s;
}
'''.replace('2b_', '2').replace('1b_', '1')

INT_LEARN = ['if ({X} < 1 || {X} > 3) {{ return -9; }} {B}', '{X} = {c}2; {B}', 'o += try A[{I}]; if ({X} == 0) {{ return -9; }} {B}',
             '{X} = {c}(({I} & 1) + 1); {B}', 'if ({X} >= 1) {{ if ({X} <= 3) {{ {B} }} }}', '{X} = {c}min(max({I}, 1), 3); {B}',
             'switch ({I}) {{ case 1, 2, 3: {B} default: o--; }}', 'while ({X} > 3) {{ {X} = {c}2; }} if ({X} > 0) {{ {B} }}',
             'if (!({X} > 0 && {X} < 4)) {{ fail Odd; }} {B}', 'int y{n} = {I}; if (y{n} < 1 || y{n} >= 4) {{ return -9; }} {B}', '{X} = {c}2; if (T == 2) {{ {X} = {c}3; }} {B}',
             'o += try sum1(A[{I}:3]); if ({X} != 0) {{ {B} }}', 'if ({X} == 2) {{ {B} }}', '{X} = {c}(T & 1); {X}++; {B}']
INT_USE = ['(try A[{I}])', '(try LA[{I}])', '(try M[{I}][1])', '(try M[1][{I}])', '(try M[{I}][{I}])', '(try sum1(A[{I}:]))', '(try sum1(A[:{I}]))', '(try sum1(M[{I}]))', '(try sum1(A[1:{I}]))',
           '(100 / {I} catch 55)', '(100 % {I} catch 55)', '(try get_int(BB, {I} * 4))', '(try get_short(BB, {I} * 5))', '(try K[{I}])', '(int)(try KB[{I}])', '(try A[{I} - 1])', '(try BB[(find(BB, 75, {I} - 3) + 16) & 15])', '(find(BB, 1, {I} - 3))', '(find(BB, "K", {I} - 3))', '(skip(BB, "K&p%q", {I}) - {I})', '(skip(BB, "K&%pq", {I} * 2 - 4))', '(100 / KL[{I} + 1] catch 5)', '(A[KL[{I}] - 1] catch 6)', '(100 / KM[{I} - 1][{I}] catch 5)', '(try K[3 - KM[{I} & 1][{I}]])', '(try A[3 - {I}])', '(try A[K[{I} & 3]])',
           '(try LM[{I} - 1][{I}])', '(try A[min({I}, 3)])', '(try A[{I} > 3 ? 0 : {I}])', '(try A[try A[{I}]])', '(try H.a[{I}])', '(try P.a[{I}])', '(try PA[{I} - 1].a[{I}])', '(try copy(LA, A[{I}:]))', '(try put1(A[{I}:]))', '(try A[(int)(byte){I}])']
INT_DO = ['try A[{I}] = 7;', 'try A[{I}] += 3;', 'try LA[{I}] = 7; o += LA[0];', 'try M[{I}][{I}] -= 7;', 'try put_int(BB, {I} * 4, 77);', 'try fill(A[{I}:], 3);', 'try o /= {I};', 'try o %= {I};', 'try A[{I}] = try A[{I} - 1];',
          'for (int q = 0; q < {I}; q++) {{ try A[q] += q; }}', 'for (int q = {I}; q > 0; q--) {{ try A[q] += q; }}', 'for (int q = {I}; q < 4; q++) {{ try A[q] += q; }}', 'for (int q = 0; q <= {I}; q += 2) {{ o += try A[q]; }}', 'copy(A, {I}, LA, 0, 1);', 'try swapr(A[{I}], A[0]);', 'try A[{I}]++;']

class Place:
    def __init__(s, name, x, change, effect, params='', args='', pre='', cast='', ty='int', learn=None, use=None, do=None, unsafe=()):
        s.__dict__.update(name=name, x=x, change=change, effect=effect, params=params, args=args, pre=pre, cast=cast, ty=ty, learn=learn or INT_LEARN, use=use or INT_USE, do=do or INT_DO)
        s.unsafe = unsafe
    def fill(s, t, **k):
        i = s.x if s.ty == 'int' else f'(int)({s.x})'
        return t.format(X=s.x, I=i, c=f'({s.ty})' if s.ty != 'int' else '', **k)

def ref_int(name, alias, change, effect, unsafe=()):
    """an int& that is the same memory as `alias`"""
    own = ['r = N;', 'r += N;', 'r--;', 'int z = N; try swapr(r, z);']
    calls = ['(try setr(r))', '(try setr2(r))', '(try setri(r))', '(try setrd(r, 3))']
    return Place(name, 'r', own + change, calls + effect, params='int& r', args=alias, unsafe=unsafe)

LEN_LEARN = ['if (len({V}) < 4) {{ return -9; }} {B}', 'o += {E}; {B}', 'if (gx < 0 || gx >= len({V})) {{ return -9; }} {B}', 'try resize({V}, 5); {B}', 'if (len({V}) > 3) {{ {B} }}', 'int y{n} = len({V}); if (y{n} < 4) {{ return -9; }} {B}', 'while (len({V}) < 4) {{ try resize({V}, len({V}) + 1); }} {B}']
def vec(name, v, change, effect, e, w, args='', params=''):
    learn = [t.replace('{V}', v).replace('{E}', e(2)) for t in LEN_LEARN]
    use = [e(2), e('gx'), e(3), e(f'len({v}) - 1'), e('(gx & 3)')]
    do = [w(2), w('gx'), f'for (int q = 0; q < 4; q++) {{{{ o += {e("q")}; }}}}', f'for (int q = 0; q < len({v}); q++) {{{{ o += {e("q")}; }}}}', f'for (int q = len({v}) - 1; q >= 0; q--) {{{{ {w("q")} }}}}', f'for (int q = 0; q < len({v}); q++) {{{{ {w("q")} if (q == 1 && flag) {{{{ {{C}} }}}} o += {e("q")}; }}}}']
    return Place(name, 'gx', change, effect, params=params, args=args, learn=learn, use=use, do=do)

H_LEARN = ['o += try {p}.v; {B}', 'try {p}.v = 1; {B}', 'if (!alive({r})) {{ return -9; }} {B}', 'if (alive({r})) {{ {B} }}', 'try {p}.x += try {p}.v; {B}', 'o += {p}.v catch 5; {B}', 'if (T < 5 && (try {p}.v) < 100) {{ {B} }}', 'for (int w{n} = 0; w{n} < 2; w{n}++) {{ o += try {p}.v; }} {B}', 'if (flag) {{ o += try {p}.v; }} else {{ o -= try {p}.x; }} {B}']
def handle(name, p, change, effect, params='', args='', pre=''):
    us = 1 if 'unsafe' in pre else ()
    f = lambda l: [t.replace('{p}', p).replace('{r}', '(try ' + p + ')' if p == 'p.next' else p) for t in l]
    return Place(name, p, change, effect, params=params, args=args, pre=pre, unsafe=us, learn=f(H_LEARN),
        use=f(['(try {p}.v)', '(try {p}.a[1])', '(try {p}.sub.x)', '(try sum1({p}.a))', '({p}.v catch 77)', '(try setr({p}.x))', '(try {p}.a[(try {p}.v) & 3])', '(alive({r}) ? 1 : 2)', '(try setin({p}.sub))']),
        do=f(['try {p}.v = 3;', 'try {p}.a[2] += 3;', 'try {p}.v++;', 'try {p}.sub.x = try {p}.v;', 'for (int q = 0; q < 3; q++) {{ o += try {p}.a[q]; }}', 'for (int q = 0; q < 3; q++) {{ try {p}.a[q] = q; if (q == 1 && flag) {{ {C} }} }}', 'try fill({p}.a, 3);', '{p}.v = 3 catch {{ o++; }}', 'try free {r};', 'O@ c{n} = {r}; o += try c{n}.v;']))

PLACES = [
    Place('local', 'x', ['x = N;', 'x += N;', 'x++;', 'x -= 5;', 'x *= N;', 'x = try retn();', 'if (N > 3) { x = N; }', 'int z = N; try swapr(x, z);', 'try two_r(z0, x);', 'x = 1 / (N - 9) catch N;', 'setrf(x) catch { o++; }', 'setrf(x) catch { x = 2; }', 'x = 3; x += x;', 'for (int z = 0; z < 2; z++) { x += 2; }', 'while (x < N) { x += 3; }', 'x ^= N;', 'x <<= 2;', 'x >>= N & 1;', 'x = -x;', 'x = ~x;'],
          ['(try setr(x))', '(try setr2(x))', '(try setri(x))', '(try setrd(x, 2))', '(setrf(x) catch 0)', '(try setrif(x))', '(try swapr(x, z0))'], pre='int x = gx; int z0 = N;',
          unsafe=[('unsafe { int* p = &x; *p = N; }', None), (None, '(try setr(x))')]),
    Place('local_ptr', 'x', ['unsafe { up(&x); }', 'unsafe { *p = N; }', 'unsafe { int** pp = &p; **pp = N; }', 'unsafe { p[0]++; }'], [], pre='int x = gx; int* p; unsafe { p = &x; }', unsafe=1),
    Place('gp_local', 'x', ['unsafe { *GP = N; }', 'unsafe { wgp(); }', 'unsafe { *p = N; }'], ['(try ws())', '(try ws2())', '(try wsv1())'], pre='int x = gx; int* p; unsafe { p = &x; GP = p; }', unsafe=1),
    Place('gp_param', 'a', ['unsafe { *GP = N; }', 'unsafe { keep(&a); } try ws();'], ['(try ws())'], params='int a', args='gx', pre='unsafe { GP = &a; }', unsafe=1),
    Place('gp_late', 'x', ['unsafe { GP = &x; } try ws();', 'unsafe { keep(&x); } try ws2();', 'unsafe { GP = &x; GPP = &GP; wgpp(); }', 'unsafe { setv(view(&x, 1)) catch {} }'], [], pre='int x = gx;', unsafe=1),
    Place('gp_global', 'gx', ['unsafe { *GP = N; }', 'unsafe { wgp(); }', 'unsafe { (*GP)++; }', 'unsafe { swapr(*GP, Q.x) catch {} }'], ['(try ws())', '(try ws2())', '(try wslp())'], pre='unsafe { GP = &gx; }', unsafe=1),
    Place('gp_ref', 'r', ['unsafe { *GP = N; }', 'gx = N;'], ['(try ws())', '(try ws2())'], params='int& r', args='gx', pre='unsafe { GP = &r; }', unsafe=1),
    Place('gp_deref_ref', 'r', ['x = N;', 'unsafe { *GP = N; }', 'try setr(x);'], ['(try ws())', '(try setr(x))'], params='int& r, int& x', args='CALLER', pre='', unsafe=1),
    Place('gp_elem', 'v[1]', ['unsafe { GP[1] = N; }', 'unsafe { int* q = v; q[1] = N; }', 'unsafe { keepv(v); } try ws1();'], ['(try ws1())', '(try wsv())'], pre='int v[4]; v[1] = gx; unsafe { GP = v; }', unsafe=1),
    Place('gp_row', '(w[(gx & 1) + 1])', ['try ws1();', 'unsafe { GP[2] = N; }', 'unsafe { GP = &w[2]; } try ws(); unsafe { GP = w; }', 'unsafe { setv(view(&w[1], 2)) catch {} }'], ['(try ws1())', '(try wsv())'], pre='int w[4] = { 1, 1, 1, 1 }; unsafe { GP = w; }', learn=['if (N < 100) {{ {B} }}', '{B}', 'w[2] = 2; {B}', 'fill(w, 3); {B}'], unsafe=1),
    Place('gp_row_late', '(w[(gx & 1) + 1])', ['unsafe { GP = &w[1]; } try ws();', 'unsafe { GP = &w[0]; } try ws1();', 'unsafe { c_keep(&w[1]); c_poke(N); }', 'unsafe { up(&w[1]); }', 'unsafe { GP = w; } try wsv();', 'unsafe { GP = w + 2; } try ws();'], [], pre='int w[4] = { 1, 1, 1, 1 };', learn=['if (N < 100) {{ {B} }}', '{B}', 'w[2] = 2; {B}', 'fill(w, 3); {B}'], unsafe=1),
    Place('gp_struct', 's.sub.x', ['unsafe { GSP.sub.x = N; }', 'unsafe { *GSP = Q; }', 'unsafe { ups(GSP); }', 'unsafe { GSP.sub = Q.sub; }', 'unsafe { setin(GSP.sub) catch {} }'], ['(try wsp())', '(try wsa())'], pre='S s = P; unsafe { GSP = &s; }', unsafe=1),
    Place('gp_structin', 's.sub.x', ['unsafe { GIP.x = N; }', 'unsafe { *GIP = Q.sub; }'], ['(try wsi())'], pre='S s = P; unsafe { GIP = &s.sub; }', unsafe=1),
    Place('gp_gstruct', 'P.sub.x', ['unsafe { GSP.sub.x = N; }', 'unsafe { *GSP = Q; }', 'unsafe { setr(GSP.sub.x) catch {} }'], ['(try wsp())', '(try wsa())', '(try wsi())'], pre='unsafe { GSP = &P; GIP = &P.sub; }', unsafe=1),
    Place('gp_objref', 'r', ['unsafe { *GP = N; }', 'unsafe { O* q = (O*)H; q.x = N; }', 'try free H; H = try new O; try H.x = N;'], ['(try ws())', '(try mH())'], params='int& r', args='H.x', pre='unsafe { GP = &H.x; }', unsafe=1),
    Place('gp_heap', '(*p)', ['*p = N;', 'try ws();', 'int* q = p; q[0] = N;', 'try setr(*p);'], [], params='', pre='unsafe { int* p = new int[4]; *p = gx; GP = p;', unsafe=1),
    Place('global_ref', 'gx', ['r = N;', 'r++;', 'try swapr(r, z0);', 'r = try retn();'], ['(try setr(r))', '(try setr2(r))', '(try setrd(r, 2))', '(try two_r(z0, r))'], params='int& r', args='gx', pre='int z0 = N;'),
    Place('global_sref', 'P.sub.x', ['s.sub.x = N;', 's = Q;', 's.sub = Q.sub;', 't.x = N;', 't = Q.sub;'], ['(try setin(t))', '(try sets(s))', '(try setsall(s))', '(try setin(s.sub))', '(try setr(t.x))'], params='S& s, In& t', args='P, P.sub'),
    Place('global_view', 'GA[1]', ['try v[1] = N;', 'fill(v, N);', 'copy(v, K);'], ['(try setv(v))', '(try setr(v[1]))'], params='int[] v', args='GA'),
    Place('c_local', 'x', ['unsafe { c_poke(N); }', 'unsafe { c_keep(&x); c_poke(N); }'], ['(try csafe())'], pre='int x = gx; unsafe { c_keep(&x); }', unsafe=1),
    Place('c_elem', 'v[1]', ['unsafe { c_poke1(N); }'], ['(try csafe1())'], pre='int v[4]; v[1] = gx; unsafe { c_keep(v); }', unsafe=1),
    Place('c_row', '(w[(gx & 1) + 1])', ['unsafe { c_poke1(N); }', 'unsafe { c_keep(&w[1]); c_poke(N); }'], ['(try csafe1())'], pre='int w[4] = { 1, 1, 1, 1 }; unsafe { c_keep(w); }', learn=['if (N < 100) {{ {B} }}', '{B}', 'w[2] = 2; {B}', 'fill(w, 3); {B}'], unsafe=1),
    Place('c_global', 'gx', ['unsafe { try cb_set(N); }', 'unsafe { c_back(cb_set, N); }', 'unsafe { c_pair_set(N); }', 'unsafe { c_keep(&gx); c_poke(N); }'], ['(try csafeset())'], unsafe=1),
    Place('c_gfield', 'P.x', ['unsafe { try cb_set(N); }', 'unsafe { c_back(cb_set, N); }', 'unsafe { c_pair_set(N); }'], ['(try csafeset())'], unsafe=1),
    Place('c_ref', 'r', ['unsafe { try cb_set(N); }', 'unsafe { c_back(cb_set, N); }', 'unsafe { c_pair_set(N); }'], ['(try csafeset())'], params='int& r', args='GA[1]', unsafe=1),
    Place('c_sref', 's.n', ['unsafe { s.n = N; }', 'unsafe { c_pair_set(N); }', 'unsafe { cpair.n = N; }'], ['(try csafeset())'], params='Pair& s', args='CPAIR', learn=[t for t in INT_LEARN if '{X} =' not in t and '{X}++' not in t], unsafe=1),
    Place('c_gives', 'x', ['x = N;'], [], pre='int x = 0; unsafe { x = c_ask(gx); x += c_view(gx); x &= 3; }', unsafe=1),
    Place('param', 'a', ['a = N;', 'a += N;', 'a--;', 'try swapr(a, b);'], ['(try setr(a))', '(try setrd(a, 2))', '(setrf(a) catch 0)'], params='int a, int b', args='gx, N'),
    Place('global', 'gx', ['gx = N;', 'gx += N;', 'gx++;', 'gx--;', 'try swapr(gx, Q.x);', 'try two_r(o, gx);', 'try two_r(gx, gx);', 'mgxf() catch { o++; }', 'if (N > 3) { gx = N; }'],
          ['(try mgx())', '(try mgx2())', '(mgxf() catch 0)', '(try mgxd(3))', '(try setr(gx))', '(try setrd(gx, 1))', '(try meverything())']),
    Place('global_ptr', 'gx', ['unsafe { upg(); }', 'unsafe { upgd(); }', 'unsafe { up(&gx); }', 'unsafe { int* p = &gx; *p = N; }', 'unsafe { gx = N; }', 'unsafe { int* p = &gx; p[0] += N; }'], ['(try uo())'], unsafe=1),
    Place('gfield', 'P.x', ['P.x = N;', 'P = Q;', 'P = PA[2];', 'P = try mks();', 'P.x++;', 'P.x -= 6;', 'P.b = 3; P.x = N;'], ['(try mPx())', '(try mP())', '(try setr(P.x))', '(try sets(P))', '(try setsall(P))', '(try mPin())', '(try setsin(P))']),
    Place('gfield2', 'P.sub.x', ['P.sub.x = N;', 'P.sub = Q.sub;', 'P = Q;', 'P.sub.x += 4;'], ['(try mPin())', '(try mPinx())', '(try setr(P.sub.x))', '(try setin(P.sub))', '(try setsin(P))', '(try sets(P))', '(try setsall(P))', '(try mP())']),
    Place('gdeep4', 'deep.d.d.d.d.x', ['deep.d.d.d.d.x = N;', 'D5 z; deep = z;', 'D4 z; z.d.d.d.x = N; deep.d = z;', 'D1 z; z.x = N; deep.d.d.d.d = z;', 'D2 z; z.d.x = N; deep.d.d.d = z;'], ['(try setr(deep.d.d.d.d.x))']),
    Place('gdeep3', 'dd.d.d.d.x', ['dd.d.d.d.x = N;', 'D4 z; dd = z;', 'D1 z; z.x = N; dd.d.d.d = z;', 'D2 z; z.d.x = N; dd.d.d = z;', 'D3 z; z.d.d.x = N; dd.d = z;'], ['(try setr(dd.d.d.d.x))'], pre='D4 dd; dd.d.d.d.x = gx;'),
    Place('lfield', 's.x', ['s.x = N;', 's = Q;', 's = PA[2];', 's = try mks();', 's.x++;', 's = LS[0] catch Q;', 'try sets(s);', 'S z = Q; s = z;'], ['(try setr(s.x))', '(try sets(s))', '(try setsall(s))', '(try setsin(s))'], pre='S s = P;', unsafe=[('unsafe { ups(&s); }', None)]),
    Place('lfield2', 's.sub.x', ['s.sub.x = N;', 's.sub = Q.sub;', 's = Q;', 's.sub = Q.sub; s.x = 1;'], ['(try setr(s.sub.x))', '(try setin(s.sub))', '(try setsin(s))', '(try setsall(s))'], pre='S s = P;'),
    Place('pfield', 's.x', ['s.x = N;', 's = Q;'], ['(try setr(s.x))', '(try sets(s))'], params='S s', args='P'),
    ref_int('ref_global', 'gx', ['gx = N;', 'gx++;', 'try two_r(gx, r);', 'try two_r(r, gx);'], ['(try mgx())', '(try mgx2())', '(try setr(gx))', '(mgxf() catch 0)'], unsafe=[('unsafe { upg(); }', None), ('unsafe { up(&gx); }', None), (None, '(try uo())')]),
    ref_int('ref_gfield', 'P.x', ['P.x = N;', 'P = Q;'], ['(try mPx())', '(try mP())', '(try sets(P))', '(try setr(P.x))', '(try setsall(P))']),
    ref_int('ref_elem', 'GA[1]', ['GA[1] = N;', 'try GA[z] = N;', 'fill(GA, N);', 'fill(GA[1:2], N) catch {};', 'copy(GA, K);', 'copy(GA, 1, A, 3, 1);', 'fill(GA, N, 1, 1);', 'parallel for (int i = 0; i < 6; i++) { GA[i] = N; }'.replace('GA[i] = N', 'try GA[i] = N'), 'GA[1]++;'],
            ['(try mGA())', '(try mGAf())', '(try mGAp())', '(try mGAc())', '(try setv(GA))', '(try setv1(GA))', '(try setr(GA[1]))', '(copy(GA, 1, A, 3, 1))', '(copy(GA, A))'], unsafe=[('unsafe { upga(); }', None), ('unsafe { int* p = GA; p[1] = N; }', None)]),
    ref_int('ref_row', 'M[1][1]', ['M[1][1] = 5;', 'fill(M[1], N);', 'copy(M[1], GA);', 'try M[N & 3][N & 3] = 9;', 'try fill(M[1][1:], N);'], ['(try setv(M[1]))', '(copy(M[1], M[3]))']),
    ref_int('ref_arrstruct', 'PA[1].x', ['PA[1].x = N;', 'PA[1] = Q;', 'PA[N & 1] = Q;', 'copy(PA, 1, PA, 2, 1);', 'fill(PA, Q);'], ['(try mPA())', '(try mPAall())', '(try sets(PA[1]))', '(copy(PA, 1, PA, 2, 1))']),
    ref_int('ref_arrin', 'P.a[1]', ['P.a[1] = N;', 'P = PA[2];', 'fill(P.a, N);'], ['(try mP())', '(try setv(P.a))']),
    ref_int('ref_obj', 'H.x', ['try H.x = N;', 'try free H; H = try new O; try H.x = N;', 'try free H; H2 = try new O; try H2.x = 9;', 'try mHp();', 'for (O@ e in O) { try e.x = N; }', 'parallel for (O@ e in O) { try e.x = N; }'], ['(try mH())', '(try mHnew())', '(try mHp())', '(try seto(H))', '(try setr(H.x))'], unsafe=[('unsafe { upo(H); }', None), ('unsafe { H.x = N; }', None)]),
    Place('ref_freed', 'r', ['H = try new O;', 'O@ z = try new O;', 'for (int z = 0; z < 2; z++) { O@ y = try new O; }'], ['(try mnew())', '(try mnew2())'], params='int& r', args='H.x', pre='try free H; if (N > 3) { r = 2; }'),
    ref_int('ref_vec', 'L[2]', ['try L[2] = N;', 'try resize(L, 0); try resize(L, 5);', 'try resize(L, 1); try push(L, 9); try push(L, 9);', 'for (int q = 0; q < len(L); q++) { try L[q] = N; }', 'try L[2]++;', 'parallel for (int i = 0; i < 5; i++) { try L[i] = N; }'], ['(try mL2())', '(try mL05())', '(try setr(L[2]))']),
    ref_int('ref_vecs', 'LS[1].x', ['try LS[1].x = N;', 'try LS[1] = Q;', 'try resize(LS, 0); try push(LS, Q); try push(LS, Q);', 'try LS[1].sub = Q.sub; try LS[1].x = 9;'], ['(try mLSx())', '(try mLS05())', '(try setr(LS[1].x))', '(try sets(LS[1]))']),
    Place('ref_twice', 'r', ['t = N;', 'r = N;', 't += 7;', 'try swapr(r, t); t = 9;'], ['(try setr(t))', '(try two_r(r, t))'], params='int& r, int& t', args='gx, gx'),
    Place('ref_caller', 'r', ['t = N;', 'r = N;', 'try setr(t);'], ['(try setr(t))', '(try setr(r))'], params='int& r, int& t', args='caller, caller'),
    Place('ref_views', 'r', ['try v[1] = N;', 'fill(v, N);', 'copy(v, K);', 'copy(v, 1, K, 0, 1);', 'fill(v[1:], N) catch {}'], ['(try setv(v))', '(try setv1(v))', '(try setr(v[1]))', '(copy(v, A))'], params='int& r, int[] v', args='GA[1], GA'),
    Place('sref', 's.x', ['s.x = N;', 's = Q;', 'P.x = N;', 'P = Q;', 's = try mks();', 's.x += 7;'], ['(try setr(s.x))', '(try sets(s))', '(try setsall(s))', '(try mPx())', '(try mP())', '(try sets(P))', '(try setr(P.x))'], params='S& s', args='P', unsafe=[('unsafe { ups(&P); }', None), ('unsafe { ups(&s); }', None)]),
    Place('sref2', 's.sub.x', ['s.sub.x = N;', 's.sub = Q.sub;', 'P.sub.x = N;', 's = Q;', 'P.sub = Q.sub;', 't.x = N;', 't = Q.sub;', 'try setin(t);'], ['(try setr(s.sub.x))', '(try setin(s.sub))', '(try setsin(s))', '(try mPin())', '(try mPinx())', '(try setin(P.sub))', '(try setin(t))'], params='S& s, In& t', args='P, P.sub'),
    Place('sref_vec', 's.x', ['try LS[1].x = N;', 'try resize(LS, 0); try push(LS, Q); try push(LS, Q);', 'try LS[1] = Q;'], ['(try mLSx())', '(try mLS05())'], params='S& s', args='LS[1]'),
    Place('sref_const', 's.x', ['P.x = N;', 'P = Q;'], ['(try mPx())', '(try setr(P.x))'], params='const S& s', args='P', learn=[t for t in INT_LEARN if '{X} =' not in t and '{X}++' not in t]),
    Place('ref_const', 'r', ['gx = N;', 'gx++;'], ['(try mgx())', '(try setr(gx))'], params='const int& r', args='gx', learn=[t for t in INT_LEARN if '{X} =' not in t and '{X}++' not in t]),
    Place('lelem', 'v[1]', ['v[1] = N;', 'try v[gx - 1] = N;', 'fill(v, N);', 'copy(v, GA); v[1]++; v[1] = N;', 'copy(v, A[2:]) catch {}', 'v[1] += 3;', 'fill(v, N, 1, 1);', 'fill(v[1:], N) catch {}'], ['(try setr(v[1]))', '(try setv(v))', '(try setv1(v))', '(copy(v, 1, A, 3, 1))', '(copy(v, Q.a))'], pre='int v[4]; v[1] = gx;'),
    Place('lelem_only', '(w[(gx & 1) + 1])', ['w[2] = 3;', 'try w[gx] = 1;', 'try w[gx + 1] -= 9;', 'fill(w, 3); w[1] = 4;', 'fill(w, N, 0, 3);'], ['(copy(w, 0, A, 0, 4))'], pre='int w[4] = { 1, 1, 1, 1 };', learn=['if (N < 100) {{ {B} }}', '{B}', 'w[2] = 2; {B}', 'fill(w, 3); {B}']),
    Place('lrow', 'm[1][1]', ['m[1][1] = N;', 'fill(m[1], N);', 'copy(m[1], Q.a);', 'try m[N & 1][1] = N;', 'copy(m[1], 1, A, 3, 1);'], ['(try setr(m[1][1]))', '(try setv(m[1]))'], pre='int m[3][4]; m[1][1] = gx;'),
    Place('lstructarr', 's.a[1]', ['s.a[1] = N;', 'fill(s.a, N);', 's = Q; s.a[1] = 9;'], ['(try setr(s.a[1]))', '(try setv(s.a))'], pre='S s; s.a[1] = gx;'),
    Place('larrstruct', 's[1].x', ['s[1].x = N;', 's[1] = Q;', 'fill(s, Q);', 'copy(s, 1, PA, 2, 1);', 's[1].sub = Q.sub; s[1].x = 9;'], ['(try setr(s[1].x))', '(try sets(s[1]))', '(try setsall(s[1]))'], pre='S s[2]; s[1].x = gx;'),
    Place('gelem', 'GA[1]', ['GA[1] = N;', 'fill(GA, N);'], ['(try mGA())', '(try setr(GA[1]))']),
    Place('obj', '(try H.x)', ['try H.x = N;'], ['(try mH())', '(try mHnew())', '(try setr(H.x))'], learn=[t for t in INT_LEARN if '{X} =' not in t and '{X}++' not in t]),
    Place('const_view', 'v[1]', ['A[1] = N;'], ['(try setr(A[1]))'], params='const int[] v', args='A', learn=['if (len(v) < 4) {{ return -9; }} if (((try v[1])) > 0) {{ {B} }}'], use=['(try A[try v[1]])', '(try v[try v[1]])'], do=['try A[try v[1]] = 2;']),
    vec('len', 'L', ['try resize(L, 0);', 'try resize(L, N & 3);', 'try resize(L, len(L) - 3);', 'try push(L, 3);', 'resize(L, -1) catch { o++; }', 'if (N > 3) { try resize(L, 1); }', 'while (len(L) > 1) { try resize(L, len(L) - 1); }', 'try resize(L, 9); try resize(L, 1);'], ['(try mL0())', '(try mLn())', '(try mLs(1))', '(try mLs(N))', '(mLs(-1) catch 0)', '(try mLp())', '(try meverything())'], lambda i: f'(try L[{i}])', lambda i: f'try L[{i}] = 7;'),
    vec('lens', 'LS', ['try resize(LS, 0);', 'try resize(LS, len(LS) - 2);'], ['(try mLS0())', '(try mLS05())'], lambda i: f'(try LS[{i}].x)', lambda i: f'try LS[{i}].x = 7;'),
    vec('lenm', 'LM', ['try resize(LM, 0);', 'try resize(LM, 2);'], [], lambda i: f'(try LM[{i}][1])', lambda i: f'try fill(LM[{i}], 7);'),
    handle('hlocal', 'p', ['try free p;', 'try free H;', 'p = null;', 'p = H2; try free H2;', 'try free p; p = try new O; try free p;', 'try free p; O@ z = try new O; try z.v = 7;', 'for (O@ e in O) { try free e; }', 'p = HA[1]; try free HA[1];', 'free p catch { o++; }', 'if (N > 3) { try free p; }', 'try mHref(p);', 'p = H2;'],
           ['(try mHfree())', '(try mHall())', '(try mHnew())', '(try mHthru(p))', '(try mHref(p))', '(try mHref2(p))', '(try mHstale(p))', '(try meverything())'], pre='O@ p = H;'),
    handle('hptr', 'p', ['unsafe { *GOP = null; }', 'unsafe { O@ z = *GOP; free z catch {} }'], ['(try wso())', '(try wsf())'], pre='O@ p = H; unsafe { GOP = &p; }'),
    handle('hgptr', 'H', ['unsafe { *GOP = null; }', 'unsafe { *GOP = H2; } try free H2;'], ['(try wso())', '(try wsf())'], pre='unsafe { GOP = &H; }'),
    handle('hc', 'H', ['unsafe { try cb_free(1); }', 'unsafe { c_back(cb_free, 1); }'], ['(try csafefree())'], pre='unsafe { }'),
    handle('hcl', 'p', ['unsafe { try cb_free(1); }', 'unsafe { c_back(cb_free, 1); }'], ['(try csafefree())'], pre='O@ p = H; unsafe { }'),
    handle('hargs', 's.h', ['s.h = null;', 'P.h = null;', 'try free H;', 'P = Q;'], ['(try mP())', '(try mHfree())', '(try mHref(P.h))'], params='S& s', args='P'),
    handle('hvec', '(try LS[1].h)', ['try LS[1].h = null;', 'try free H;', 'try resize(LS, 1); try resize(LS, 2);'], ['(try mLS05())', '(try mHfree())', '(try mHref(LS[1].h))']),
    handle('hret', '(try whoH())', ['H = null;', 'try free H;'], ['(try mHset())', '(try mHnull())']),
    handle('hidx', 'HA[gx & 1]', ['HA[0] = null;', 'gx = 1; HA[1] = null;', 'try free HA[0];'], ['(try mHall())', '(try mgx())']),
    handle('hparam', 'p', ['try free p;', 'try free H;', 'p = null;', 'p = try new O; try free p;', 'try mHstale(p);'], ['(try mHfree())', '(try mHthru(p))', '(try mHref(p))', '(try mHthru(p2))'], params='O@ p, O@ p2', args='H, H'),
    handle('hglobal', 'H', ['try free H;', 'H = null;', 'H = H2;', 'try free H; H = H2;'], ['(try mHfree())', '(try mHset())', '(try mHnull())', '(try mHnew())', '(try mHref(H))']),
    handle('href', 'p', ['p = null;', 'H = null;', 'try free p;', 'p = H2;', 'H = H2; try free H;'], ['(try mHset())', '(try mHnull())', '(try mHref(H))', '(try mHstale(p))'], params='O@& p', args='H'),
    handle('hfield', 'P.h', ['P.h = null;', 'try free P.h;', 'P = Q;', 'try free H;'], ['(try mP())', '(try mHfree())', '(try mHref(P.h))']),
    handle('hsfield', 's.h', ['s.h = null;', 'try free s.h;', 's = Q;'], ['(try mHfree())', '(try mHref(s.h))', '(try setsall(s))'], pre='S s = P;'),
    handle('helem', 'HA[1]', ['HA[1] = null;', 'try free HA[1];'], ['(try mHref(HA[1]))', '(try mHall())']),
    handle('heach', 'e', ['try free e;', 'for (O@ z in O) { try free z; }', 'try mHall();'], ['(try mHthru(e))', '(try mHall())'], pre='for (O@ e in O) {'),
    handle('hchain', 'p.next', ['try p.next = null;', 'try free p.next;', 'p = H2;', 'try free p;'], ['(try mHall())', '(try mHref(p.next))'], pre='O@ p = H; try p.next = H2; try H2.next = H;'),
    handle('hwalk', 'p', ['p = try p.next;', 'O@ z = try p.next; try free p; p = z;', 'p = try p.next; p = try p.next;', 'try free p.next; p = try p.next;'], ['(try mHref(p))'], pre='O@ p = H; try p.next = H2; try H2.next = HA[0];'),
]
for ty, g in (('byte', 'gb'), ('sbyte', 'gsb'), ('short', 'gs'), ('ushort', 'gus'), ('uint', 'gu'), ('long', 'gl'), ('ulong', 'gul')):
    big = {'byte': '253', 'sbyte': '125', 'short': '32765', 'ushort': '65533', 'uint': '4294967293u', 'long': '4294967293L', 'ulong': '18446744073709551613uL'}[ty]
    for name, x, pre in ((ty, 'x', f'{ty} x = {g};'), ('g' + ty, g, '')):
        PLACES.append(Place(name, x, [f'{x} = ({ty})N;', f'{x} += ({ty}){big};', f'{x}++;', f'{x}--; {x}--; {x}--;', f'{x} -= ({ty})3;', f'{x} *= ({ty})N;', f'{x} = ({ty})(-{x});' if ty[0] != 'u' else f'{x} = ({ty})(({ty})0 - {x});', f'{x} ^= ({ty})N;', f'{x} <<= ({ty})7;', f'{x} = ({ty})(N * 65537);', f'{x} = ({ty})(~{x});'], ['(try setb(gb))'] if ty == 'byte' else [], pre=pre, ty=ty))

# where the change happens: C a statement, E an expression that is 0; U the use as an expression, D as a statement
STMT = ['{C} {D}', 'if (T == 1) {{ {C} }} {D}', '{D} {C} {D}', 'for (int k = 0; k < 3; k++) {{ {D} {C} }}', 'for (int k = 0; k < 3; k++) {{ if (k == 1) {{ {C} continue; }} {D} }}',
        'int k = 0; while (k < 3) {{ k++; {D} if (T == 1) {{ {C} break; }} }} {D2}', 'switch (T) {{ case 0: {C} case 1: o++; default: o += 2; }} {D}', 'for (int k = 0; k < 2; k++) {{ for (int j = 0; j < 2; j++) {{ {C} }} {D} }}',
        'for (int k = 0; k < 2; k++) {{ for (int j = 0; j < 2; j++) {{ {D} }} {C} }}', 'if (T == 0) {{ o++; }} else {{ {C} }} {D}', 'while (true) {{ {D} {C} if (o > 50 || T == 1) {{ break; }} o += 30; }} {D2}',
        'int k = 0; while (true) {{ if (k == 2) {{ {C} }} {D} if (k >= 3) {{ break; }} k++; }}', 'for (int k = 0; k < 3; k++) {{ if (k == 0) {{ continue; }} {D} if (k == 1) {{ {C} break; }} }} {D2}',
        'for (int k = 0; k < 3; k++) {{ {D} for (int j = 0; j < 3; j++) {{ if (j == T) {{ {C} continue; }} if (k == 1) {{ break; }} }} }}', '{{ {C} }} {D}', 'for (int k = 3; k > 0; k--) {{ {D} if (k == 2) {{ {C} }} else if (k == 1) {{ return o; }} }}',
        'o += {U}; {C} o += {U};', 'o += {U}; if (T == 1) {{ {C} }} o += {U};', 'for (int k = 0; k < 4; k += 2) {{ o += {U}; {C} }}', 'int y{n}b = {U}; {C} o += y{n}b + {U};', '{C} o += T > 0 ? {U} : 3;', 'if (T >= 0 && {U} > 0) {{ {C} }} o += {U};']
STMT += ['switch (T) {{ case 1: {C} }} {D}', 'switch (T) {{ case 2, 1: {C} case 0: {D} }} {D2}', 'switch (kind) {{ case RED: {C} case BLUE: {D} }} {D2}', 'switch ({I}) {{ case 3, 1, 2: {D} case 0, -1, 4: {C} default: {C} {D2} }} {D}', 'switch (T) {{ case 1: {C} return o; case 0: {C} }} {D}', 'odd(0) catch {{ {C} }} {D}', 'odd(T) catch {{ {C} }} {D}', 'for (int k = 0; k < 3; k++) {{ {D} odd(k - 1) catch {{ {C} continue; }} o += {U}; }}', 'for (int k = 0; k < 3; k++) {{ {D} odd(k) catch (er) {{ {C} if (T == 2) {{ break; }} }} }} {D2}',
         'int k = 0; while (k < 3) {{ k++; int y{n}d = odd(k & 1) catch {{ {C} continue; }}; o += y{n}d; {D} }}', 'for (int k = 0; k < 2; k++) {{ {C} for (int j = 0; j < 2; j++) {{ {D} if (j == T) {{ {C} }} }} {D2} }}', '{D} {C} {D2} {C} {D}', 'switch ({U} & 3) {{ case 0: {C} case 1, 2: {D} default: {C} {D2} }} {D}',
         'for (int k = 0; k < 3; k++) {{ if (T == 0) {{ {C} }} else if (k == 1) {{ {D} continue; }} else {{ o += {U}; }} {D2} }}', 'int y{n}f = odd(T) catch {{ {C} return o; }}; {D} o += y{n}f;', 'if (T > 0) {{ {C} if (T > 1) {{ return o; }} }} {D}', 'if (T == 1) {{ {C} }} else {{ {D} }} if (T == 1) {{ o++; }} else {{ {D2} }}']
EXPR = ['o += fails({E}) catch {U};', 'o += (fails({E}) catch {U}) + {U};', 'for (int k = 0; k < 2; k++) {{ o += two({U}, (try odd(T + {E}))) catch {U}; }}', 'fails({E}) catch {{ {D} }} {D}', 'for (int k = 0; k < 2; k++) {{ {D} for (int j = 0; j < 1; j += 1 + {E}) {{ }} }}', 'for (int k = 0; k < 2; k++) {{ {D} for (int j = {E}; j < 1; j++) {{ }} {D2} }}', 'for (int k = 0; k < 2; k++) {{ {D} while ({E} != 0) {{ o++; }} }}', 'for (int k = 0; k < 2; k++) {{ {D} switch ({E}) {{ case 1: o++; default: o--; }} }}', 'odd(0) catch {{ o += {E}; }} {D}', 'o += (odd(T) catch {E}) + {U};', 'for (int k = 0; k < 3; k = k + 1 + {E}) {{ {D} }} {D2}', 'for (int k = 0; k < 3 && {E} == 0; k++) {{ {D} if (k == 1) {{ continue; }} o += {U}; }}', 'for (int k = 0; k < 3; k += (T == 1 ? {E} : 0) + 1) {{ {D} }}', 'for (int k = 2; k >= 0 - {E}; k--) {{ {D} o += {U}; }}',
        'while (true) {{ {D} if ({E} == 0 && o >= 0) {{ break; }} o += 30; }} {D2}', 'for (int k = 0; k < 2; k++) {{ for (int j = {E}; j < 2 - {E}; j++) {{ {D} }} {D2} }}', 'odd({E}) catch {{ {D} }}', 'o += {U}; for (int k = 0; k < 3; k++) {{ o += (odd(k) catch {E}) + {U}; }}', 'o += {E} + {U};', 'o += {U} + {E};', 'o += {U} + {E} + {U};', 'o = two({E}, {U}) catch 5;', 'o += try two({U}, {E});', 'o += min({E}, {U});', 'o += max({U}, {E}) + {U};', 'if ({E} == 0 && {U} > 0) {{ o++; }}', 'if ({U} > -9 && {E} == 0 && {U} > 0) {{ o++; }}',
        'o += {E} == 0 ? {U} : 3;', 'o += T == 1 ? {E} : 4; o += {U};', 'if (T == 1 || {E} == 0) {{ o++; }} {D}', 'if (T == 1 && {E} == 0) {{ o++; }} {D}', 'try M[{E}][{U} & 3] = 4;', 'try M[{U} & 3][{E}] = 4;', 'o += try M[{E}][{U} & 3];', 'o += try M[{U} & 3][{E}];',
        'o += try sum1(M[{E}][{U} & 3:]);', 'o += try sum1(A[{E}:{U} & 3]);', 'try A[{E}] = {U};', 'try A[{U} & 3] = {E}; {D}', 'try A[{E}] += {U};', 'for (int k = {E}; k < 2; k++) {{ {D} }}', 'for (int k = 0; k < 2 + {E}; k++) {{ {D} }}', 'for (int k = 0; k < 2; k += 1 + {E}) {{ {D} }}',
        'int k = 0; while ({E} == 0 && k < 2) {{ k++; {D} }}', 'int k = 0; while (k < 2 && {E} == 0) {{ {D} k++; }} {D2}', 'o += (T == 1 ? {E} : 0) + {U};', 'switch ({E}) {{ case 0: {D} default: o++; }}', 'o += copy(LA, {E}, A, {U} & 3, 1);', 'o += copy(LA, {U} & 3, A, {E}, 1);', 'fill(LA, {U}, {E}, 2); {D}', 'fill(LA, {E}, {U} & 3, 2); {D}',
        'o += len(try M[{E}]); {D}', 'o += len(try M[({E}) + ({U} & 3)]);', 'o += (try A[{E}]) + (int)((byte)({E}) + (byte){U});', 'o += -{E} + ~{U};', 'sink = {E}; {D}', 'sink += {U}; sink -= {E}; {D}', 'o += 9 / (1 + {E}) catch 3; {D}', 'o += ({U} catch {E}) + {U};', 'o += (bump(1) catch 2) + {E}; {D}',
        'return {E} + {U};', 'if ({E} != 0) {{ fail Odd; }} {D}', 'try bump({E}); {D}', 'o += try A[try A[{E}]]; {D}', 'o += try two(try two({E}, 1), {U});', 'bool b{n} = {E} == 0; if (b{n}) {{ {D} }}', 'o += get_int(BB, {E}) catch 1; {D}', 'try put_int(BB, {E}, {U});', 'try put_int(BB, ({U} & 3), {E}); {D}', 'print({E}, {U});',
        'for (int k = 0; k < 3; k++) {{ {D} if (k == T) {{ o += {E}; }} }}', 'for (int k = 0; k < 3; k++) {{ {D} o += k == T ? {E} : 1; }}', 'o += try A[{U} & 3] + try A[{E}]; {D}', 'try L[{E}] = {U};', 'try push(L, {E}); {D}', 'try resize(L, 5 + {E}); {D}', 'try LM[{E}][{U} & 3] = 1;', 'try H.a[{E}] += {U};', 'try HA[{E}].a[1] = {U}; {D}',
        'o += try P.a[{E}] + {U};', 'S st{n} = try PA[{E}]; o += st{n}.x; {D}', 'try PA[{E}] = P; {D}', 'try PA[{E}].sub.x = {U}; {D}', 'try o /= 1 + {E}; {D}', 'o += (long)({E}) == 0L ? {U} : 9;', 'o += find(BB, {E}, {U});', 'o += clz((uint){E}); {D}']

def math(r, x, d=0):
    """some sum of x and of what lies within bounds"""
    k = r.random()
    if d > 2 or k < .25: return r.choice([x, x, f'({x} - 4)', '(T & 3)', '((T & 1) + 1)', '(gx & 7)', '((gx & 7) - 5)', 'T', str(r.choice([1, 2, 3, 7, -1, -3, -8, 100, 65536, 2147483647])), 'N', 'len(A)', '(int)gb', '(int)gsb', '(N % 5)', '(N & 255)'])
    a, b = math(r, x, d + 1), math(r, x, d + 1)
    if k < .75: return f'({a} {r.choice(["+", "-", "*", "&", "|", "^", "+", "-"])} {b})'
    if k < .83: return f'({a} {r.choice(["/", "%"])} {r.choice(["((T & 1) + 1) catch 5", "3", "-3", "7", "((gx & 3) + 1) catch 5", "len(A)", "(-1 - (T & 1)) catch 5", f"{x} catch 5"])})'
    if k < .90: return f'({a} {r.choice(["<<", ">>"])} {r.choice(["(T & 3)", "1", "2", "7", "31", "(gx & 31)", "T", "N", "(N & 63)", "(30 + (T & 3))"])})'
    if k < .94: return f'({r.choice(["- ", "~"])}{a})'
    if k < .97: return f'(int)({r.choice(["byte", "sbyte", "short", "ushort", "uint", "long"])})({a})'
    return r.choice([f'min({a}, {b})', f'max({a}, {b})', f'({a} < {b} ? {a} : {b})', f'({a} > 0 ? {b} : {a})', f'(100 / {a} catch {b})'])

def make(seed, count, kind=''):
    r = random.Random(seed)
    cases, both = [], {}
    for p in PLACES:
        if not p.name.startswith(kind): continue
        all_unsafe = p.unsafe == 1
        ch = [(c, all_unsafe) for c in p.change] + ([(c, True) for c, _ in p.unsafe if c] if not all_unsafe else [])
        ef = [(c, all_unsafe) for c in p.effect] + ([(e, True) for _, e in p.unsafe if e] if not all_unsafe else [])
        for c, us in ch + [(e + ';', u) if not e.startswith('(copy') and 'catch' not in e else ('o += ' + e + ';', u) for e, u in ef]:
            c = c.replace('GA[z]', 'GA[N & 1]')
            if c.startswith('('): c = c[1:].replace(');', ';', 1) if c.endswith('));') else c
            both.setdefault(p.name, []).append((c, us))
            for w in STMT:
                for _ in range(count): cases.append((p, c, '0', w, us))
        for e, us in ef:
            for w in EXPR:
                for _ in range(count): cases.append((p, '', e, w, us))
    cases = [c for c in cases if not (c[0].name == 'gp_heap' and 'while' in c[3])]      # no budget there
    r.shuffle(cases)
    cases = cases[:int(os.environ.get('LIMIT') or len(cases))]
    out = []
    for n, (p, c, e, w, us) in enumerate(cases):
        learn = r.choice(p.learn)
        use = p.fill(r.choice(p.use), n=n)
        def do():
            if p.use is INT_USE and r.random() < .12:
                i = p.fill('{I}'); m = math(r, i)
                return '{ ' + r.choice([f'o += try A[{m} & 3];', f'int m{r.randrange(10**7)} = {m}; o ^= {m};', f'o += A[{m}] catch 1;', f'o += 5 / {m} catch 1;', f'if ({m} >= {i}) {{ o += {math(r, i)}; }}', f'if ({m} > 0 && {m} < 4) {{ o += {i}; }}']) + ' }'
            t = p.fill(r.choice(p.do), n=f'{n}x{r.randrange(99999)}', C=c or 'o++;')
            return f'{{ {t} }}'
        if seed > 1 and r.random() < .5:                 # another change beside it, and use between them
            d, du = r.choice([(d, u) for d, u in both[p.name] if u <= us])
            v = f'z{n}q'
            d = f'{{ {d} }}'
            t = r.choice(['{D} {d}', '{d} {D}', '{d}', 'if (T == 0) {{ {d} }} {D}', '{D} if (T != 1) {{ {d} }}', 'for (int {v} = 0; {v} < 2; {v}++) {{ if ({v} == T) {{ {d} }} {D} }}', 'odd(T) catch {{ {d} }}']).format(D=do(), d=d, v=v)
            if c: c = r.choice([f'{{ {c} }} {t}', f'{t} {{ {c} }}', f'if (T == 0) {{ {c} }} else {{ {t} }}', f'if (T == 0) {{ {c} }} {t}'])
            else: w = r.choice([w + ' ' + t.replace('{', '{{').replace('}', '}}'), t.replace('{', '{{').replace('}', '}}') + ' ' + w])
        body = w.format(I=p.fill('{I}') if p.ty != 'int' or p.use is INT_USE else 'T + 1', C=f'{{ {c} }}' if c else '', E=e, U=use, D=do(), D2=do(), n=n)
        k = r.random()                                  # and all of that again, for what comes later is before it then
        if k < .3: body = f'for (int zz{n} = 0; zz{n} < 2; zz{n}++) {{ {body} }}'
        elif k < .35: body = f'int zz{n} = 0; while (zz{n} < 2) {{ zz{n}++; {body} {do()} }}'
        elif k < .4: body = f'for (int zz{n} = 0; zz{n} < 2; zz{n}++) {{ {do()} for (int zy{n} = 0; zy{n} < 2; zy{n}++) {{ {body} }} }}'
        body = f'{{ {body} }}'
        code = p.fill(learn, B=body, n=n)
        pre = p.pre
        end = ''
        if pre.count('{') > pre.count('}'): end = ' }'
        want_la = 'LA[' in code or 'LA,' in code or 'LA)' in code
        f = f'int c{n}({p.params}) {{ int o = 0; {"int LA[4]; " if want_la else ""}{pre} {code}{end} return o; }}'
        call = f'try c{n}({p.args})'
        if p.args == 'CALLER': call = f'try w{n}()'; f += f' int w{n}() {{ int o = 0; unsafe {{ int* p = new int[2]; GP = p; o = c{n}(*p, p[0]) catch -5; o += *p; free p; }} return o; }}'
        elif p.args == 'CPAIR': call = f'try w{n}()'; f += f' int w{n}() {{ int o = 0; unsafe {{ Pair* p = c_pair(); p.n = 2; o = c{n}(*p) catch -5; }} return o; }}'
        elif 'caller' in p.args: call = f'try w{n}()'; f += f' int w{n}() {{ int caller = 2; int y = try c{n}({p.args}); return y * 5 + caller; }}'
        out.append(prove_run.Case(f'{p.name} | {learn} | {c or e} | {w}', f, call, us))
    return out

def program(cases, runs):
    us = any(c.unsafe for c in cases)
    ns = [9, -1, 4, 0, 1073741824, -2147483647, 3]
    lines = (HEAD + (UNSAFE if us else '') + AGAIN).split('\n')
    at = len(lines) + 1
    lines += [c.text for c in cases]
    lines += ['int run(int t) {', 'switch (t) {'] + [f'case {i}: return {c.call};' for i, c in enumerate(cases)] + ['default: return 0; }', '}',
        'int turn;', f'const int NS[] = {{ {", ".join(map(str, ns))} }};', 'void init() {}',
        'void tick() {', f'int t = turn / 3 / {runs}; int k = turn / 3 % {runs}; int part = turn % 3; turn++;',
        f'N = try NS[k % 7]; T = (k + t) % 3;',
        'if (part == 0) { try again(); } else if (part == 1) { int b = budget_left(); int r = try run(t); print(t, k, "gives", r, "for", b - budget_left()); } else { print(t, k, "leaves", try state()); }', '}']
    return '\n'.join(lines), at, at + len(cases) + 2, 3 * runs * len(cases)

# ---------- loops: each with much budget, and then with about as much as it needs ----------
PAIRS = [(0, 5), (0, 0), (5, 0), (-3, 4), (0, 70), (3, 200), (2147483640, 2147483647), (2147483647, 2147483640), (-2147483647, -2147483640), (-2147483640, -2147483647), (1073741820, 1073741826), (-1073741826, -1073741820),
         (250, 255), (255, 250), (120, 127), (-120, -128), (32760, 32767), (65530, 65535), (0, -1), (7, 16), (4294967290, 4294967295)]
def loop(r, depth, n):
    t = r.choice(['int'] * 9 + ['byte', 'sbyte', 'short', 'ushort', 'uint', 'long', 'ulong'])
    i = r.choice('ijk') + f'{n}{"abc"[depth]}'
    c = lambda x: x if t == 'int' else f'({t})({x})'
    up = r.random() < .6
    by = r.choice([1, 1, 1, 1, 2, 3, 4, 5, 6, 7])
    op = r.choice(['<', '<', '<', '<=', '!='] if up else ['>', '>', '>=', '>=', '!='])
    if r.random() < .06: up = not up
    end = r.choice(['b', 'b', 'b', 'gx', 'len(v)', 'len(L)', 'b - 1', 'min(b, 40)', 'max(b, -9)', '(int)gb', 'b * 2', 'try K[b & 3]', f'b - {by}', f'b + {by}', 'a + 5', 'P.x', 'ref', 'len(A)', 'a - 9', '20', 'min(len(v), b)', 'b + b', 'b - a', 'i0', 'len(try M[b & 3])', '(b & 7) + 1', '-b', '2147483647', '(int)(byte)b', '(int)(short)b', 'try retn()', 'len(K)', 'a * 2 - 1', 'min(P.x, gx)', '255', '127', '32767', '(try dec(b))', '(try dec(gx))', 'b + (try dec(P.x)) * 0', 'max(b, len(L))', 'len(v) - (i0 & 1)', '(odd(b & 1) catch 4)'])
    start = r.choice(['a', 'a', 'a', '0', '0', '1', 'gx', 'b', 'len(v) - 1', '3', 'a + 1', '-2', 'a & 7', 'len(L) - 1', 'b - 1'])
    if not up and r.random() < .5: start, end = r.choice(['b', 'len(v) - 1', 'len(L) - 1', 'b - 1', 'len(v)', '9']), r.choice(['0', '0', 'a', '-1', '1', 'gx - 3'])
    step = r.choice([f'{i}{"++" if up else "--"}'] if by == 1 else [f'{i} {"+=" if up else "-="} {c(str(by))}']) if r.random() < .93 else r.choice([f'{i} += {c("gx")}', f'{i} -= {c(str(-by if up else by))}', f'{i} = {c(f"{i} + 1")}', f'{i} += {c("o & 1")}', f'{i} *= {c("2")}', f'{i} <<= {c("1")}', f'{i} += {c("P.x")}', f'{i} += {c("1 + (try dec(b)) * 0")}', f'{i} += {c(f"{by} + (try dec(gx)) * 0")}', f'{i} -= {c("1 + (odd(o & 1) catch 0)")}'])
    x = i if t == 'int' else f'(int){i}'
    def one(d):
        k = r.random()
        if k < .16: return f'o = o * 3 + {x};'
        if k < .24: return f'o += {r.choice(["A", "v", "L", "K"])}[{x}{r.choice(["", "", " - 1", " + 1", " & 3", " - a"])}] catch 1;'
        if k < .31: return f'try {r.choice(["A", "v", "L", "v"])}[{x}{r.choice(["", "", " - a", " & 3"])}] = o;'
        if k < .36: return f'o += try {r.choice(["A", "v", "L", "v"])}[{x}];'
        if k < .47: w = r.choice(['break;', 'continue;', 'return o;', 'fail Odd;', 'break;', 'continue;']); return f'if ({r.choice([f"{x} == {r.choice([0, 1, 2, 3, 5, 60, 252])}", f"o % {r.choice([2, 3, 5])} == 1", "T == 1", f"{x} == b - 1", f"{x} - a > 3", "o > 1000", "last == 4"])}) {{ {"o += 7; " if r.random() < .4 else ""}{w} }}'
        if k < .53: return r.choice(['b--;', 'b++;', 'b = N;', 'a++;', 'gx++;', 'gx--;', 'P.x = 3;', 'ref++;', 'gx = N;', 'gb++;', 'if (T == 1) { b--; }', 'if (o > 99) { b = 0; }', 'gx = 1;'])
        if k < .57: return r.choice([f'{i}++;', f'{i}--;', f'if (T == 1) {{ {i} += {c("2")}; }}', f'{i} = {c("b")};', f'if (o > 200) {{ {i} = {c("0")}; }}', f'try setr({i});'])
        if k < .60: return r.choice(['try resize(L, len(L) - 1);', 'try push(L, 1);', 'try resize(L, 3);'])
        if k < .66: return f'try bump({x});'
        if k < .675: return f'odd({r.choice(["o & 1", "T", x])}) catch {{ {r.choice(["o++;", "continue;", "break;", "b--;", "gx = 3;", "ref++;", "return o;", "last++;"])} }}'
        if k < .69: return r.choice(['bump(2) catch { o++; }', f'o += two({x}, 1) catch 0;', 'o += spins(3) catch 9;', 'try spins(2);', 'o += try spins(o & 3);', 'try mgx();'])
        if k < .74: return f'last = {x};'
        if k < .78: return f'if (budget_left() < 3) {{ last++; }}'
        if k < .84: return f'if ({x} > {r.choice(["b", "3", "gx"])}) {{ {one(d)} }} else {{ {one(d)} }}'
        if k < .87: return f'switch ({x} & 3) {{ case 0: {one(d)} case 1: {one(d)} default: {one(d)} }}'
        if d < 2 and k < .95: return loop(r, d + 1, n)[0]
        return f'sink += {x};'
    longer = 'len(L)' in end and r.random() < .5
    body = [one(depth) for _ in range(r.choice([0, 1, 1, 1, 2, 2, 3, 4]))]
    if longer: body.append(r.choice(['if (len(L) < 90) { try push(L, 1); }', 'if ((o & 1) == 1) { try resize(L, len(L) + 2); }', 'try resize(L, max(len(L) - 1, 0));', 'try push(L, 2);']))
    k = r.random()
    if k < .1: return f'for ({t} {i} = {c(start)}; {i} {op} {c(end)};) {{ {" ".join(body[:len(body) // 2])} {step}; {" ".join(body[len(body) // 2:])} }}', by
    if k < .72: return f'for ({t} {i} = {c(start)}; {i} {op} {c(end)}{r.choice([" && o < 9999", " && T < 5", " || o == 77", " && (try dec(gx)) > -90", " && (odd(o & 1) catch 1) == 0", " && try mgx() == 0"]) if r.random() < .08 else ""}; {step}) {{ {" ".join(body)} }}', by
    at = r.randrange(len(body) + 1)
    body.insert(at, step + ';')
    test = f'{i} {op} {c(end)}'
    if k < .9: return f'{{ {t} {i} = {c(start)}; while ({test}) {{ {" ".join(body)} }} o += (int){i}; }}'.replace('(int)' + i + '; }', (i if t == 'int' else '(int)' + i) + '; }'), by
    return f'{{ {t} {i} = {c(start)}; while (true) {{ if (!({test})) {{ break; }} {" ".join(body)} }} }}', by

def make_loops(seed, count):
    r = random.Random(seed)
    out = []
    for n in range(count):
        a = loop(r, 0, n)[0]
        if r.random() < .3: a += ' ' + loop(r, 0, f'{n}x')[0]
        a = a.replace('i0', 'b')
        k = r.random()
        if k < .1: a = f'for (int z{n} = 0; z{n} < 2; z{n}++) {{ {a} }}'
        dep = ''
        if k > .93: dep = 'depth(6) '; a = f'if (T == 0 && a < 9 && b > 0) {{ o += c{n}(a + 1, b - 1, v, ref) catch 3; }} {a}'
        elif k > .88: dep = 'inline '
        out.append(prove_run.Case('loop', f'{dep}int c{n}(int a, int b, const int[] {"w" if "v[" in a and "] = o" in a else "v"}, int& ref) {{ int o = 0; {a} return o * 3 + b; }}'.replace('const int[] w', 'int[] v'), f'try c{n}(a, b, GA, {r.choice(["gx", "P.x", "sink", "GA[1]", "L[2]"])})', False))
    return out

def loop_program(cases, runs):
    head = HEAD + AGAIN + """
int last;
int dec(int& r) { r--; return r; }
int spins(int n) { int s = 0; for (int i = 0; i < n; i++) { s += i; } return s; }
void spend(int n) { for (int i = 0; i < n; i++) { last++; } }
"""
    lines = head.split('\n')
    at = len(lines) + 1
    lines += [c.text for c in cases]
    budgets = [100000, 100000, -1, 0, 1, -2, 2, 5]
    lines += ['int run(int t, int a, int b) {', 'switch (t) {'] + [f'case {i}: return {c.call};' for i, c in enumerate(cases)] + ['default: return 0; }', '}',
        f'const int FROM[] = {{ {", ".join(str(a if a < 2**31 else a - 2**32) for a, b in PAIRS)} }};', f'const int TO[] = {{ {", ".join(str(b if b < 2**31 else b - 2**32) for a, b in PAIRS)} }};', f'const int NEAR[] = {{ {", ".join(map(str, budgets))} }};',
        'int turn; int cost;', 'void init() {}', 'void tick() {', f'int d = turn % {len(budgets)}; int p = turn / {len(budgets)} % {len(PAIRS)}; int t = turn / {len(budgets) * len(PAIRS)}; turn++;',
        'N = 9; T = (p + t) % 3; try again(); gx = p; last = 0;',
        'int have = 3000; if (d == 1) { have = p; } if (d > 1) { have = cost + try NEAR[d]; } if (have < 0) { have = 0; }',
        'try spend(budget_left() - have); last = 0; int before = budget_left(); int r = -77;',
        'r = run(t, try FROM[p], try TO[p]) catch (e) { print(e); }',
        'if (d == 0) { cost = before - budget_left(); }', 'print(t, p, "gives", d, r, "left", budget_left(), last, gx, P.x, sink, len(L), GA[1], A[2]);',
        '}']
    return '\n'.join(lines), at, at + len(cases) + 2, len(budgets) * len(PAIRS) * len(cases)

# ---------- tick: phases, which only tick has: they end anywhere, and may put back what a global was ----------
PHASED = '''
void vset(int& r) { r = N; }
void vsetf(int& r) { r = N; fail Odd; }
void vspin(int& r) { r = N; while (true) { sink++; } }
void vdeep(int& r) { r = N; for (int i = 0; i < 30; i++) { try spin1(i); } if (T == 1) { fail Odd; } r = 2; }
int spin1(int n) { for (int i = 0; i < n * 40; i++) { sink++; } return 0; }
void vsets(S& s) { s.x = N; s.sub.x = N; s.a[1] = N; if (T == 1) { fail Odd; } }
void vsetv(int[] v) { for (int i = 0; i < len(v); i++) { try v[i] = N; if (T == 2) { fail Odd; } } }
void vH() { if (T == 1) { try free H; } else { H = null; } if (N > 3) { fail Odd; } }
void vfree(O@ p) { try free p; fail Odd; }
void vnull(O@& p) { p = null; }
void vL(int n) { try resize(L, 0); try resize(LS, 0); try resize(L, n); fail Odd; }
void vall(int v) { try meverything(); fail Odd; }
void vnone(int v) { sink += v; }
'''
def ticks_(seed, count):
    r = random.Random(seed)
    ps = [p for p in PLACES if not p.params and p.unsafe != 1 and '{' not in p.pre]
    out = []
    for n in range(count):
        p = r.choice(ps)
        arr = p.name in ('lelem', 'lrow', 'lstructarr', 'gelem', 'lelem_only')
        ref = p.x if p.ty == 'int' and not p.x.startswith('(') and '.next' not in p.x else 'gx'
        if p.learn[0].startswith('o += try') and '.v;' in p.learn[0]: ref = 'gx'
        def phase():
            f = r.choice([f'vset({ref})', f'vsetf({ref})', f'vspin({ref})', f'vdeep({ref})', f'vset({ref})', 'vall(3)', 'vnone(1)', 'vset(gx)', 'vdeep(gx)'] + ({'lelem': ['vsetv(v)'], 'lelem_only': ['vsetv(w)', 'vsetv(w[1:])'], 'lrow': ['vsetv(m[1])'], 'lstructarr': ['vsets(s)', 'vsetv(s.a)'], 'gelem': ['vsetv(GA)', 'vsetv(GA[1:])']}.get(p.name, [])) + (['vsets(s)'] if 'S s = P' in p.pre else []) + (['vsets(P)'] if p.x.startswith('P.') else [])
                         + (['vL(1)', 'vL(0)', 'vL(9)'] * 2 if p.name.startswith('len') else []) + (['vH()', 'vfree(H)', f'vnull({p.x})' if 'next' not in p.x else 'vH()', 'vall(1)'] * 2 if p.name.startswith('h') else []))
            t = f'phase({r.choice([1, 5, 30, 50, 100])}) {f}'
            if r.random() < .4: t += f' protect({", ".join(r.sample(["gx", "P", "GA", "H", "gb"], r.choice([1, 2, 3])))})'
            if r.random() < .4: t += ' catch { ' + r.choice(['o++;', 'gx = N;', 'return;', p.fill(r.choice(p.do), n=f'{n}q{r.randrange(99999)}', C='o++;'), 'o += 2;']) + ' }'
            return t if t.endswith('}') else t + ';'
        def do(): return '{ ' + p.fill(r.choice(p.do), n=f'{n}x{r.randrange(99999)}', C='o++;') + ' }'
        parts = [r.choice([phase, phase, do, do, lambda: r.choice([c for c in p.change])])() for _ in range(r.randrange(2, 7))]
        body = r.choice(['{0}', 'if (T == 1) {{ {1} }} {0}', '{0} if (T != 1) {{ {1} }} else {{ {2} }} {3}', '{3} {0}', 'switch (T) {{ case 0: {1} case 1: {3} default: {2} }} {0}']).format(' '.join(parts), phase(), phase(), do())
        code = p.fill(r.choice([l for l in p.learn if 'while' not in l and 'for (' not in l]), B=body, n=n)
        code = re.sub(r'return [^;]*;', 'return;', code).replace('GA[z]', 'GA[N & 1]')
        la = 'int LA[4]; ' if 'LA' in code else ''
        out.append(prove_run.Case(f'tick {p.name}', f'void tick() {{ turn++; N = try NS[turn % 7]; T = turn / 7 % 3; try again(); int o = 0; {la}{p.pre} {code} print(turn, o, try state(), budget_left()); }}', '', False))
    return out

def tick_program(cases, runs):
    lines = (HEAD + PHASED + AGAIN + 'int turn; const int NS[] = { 9, -1, 4, 0, 1073741824, -2147483647, 3 };\nvoid init() {}').split('\n')
    return '\n'.join(lines + [c.text for c in cases]), len(lines) + 1, 10**9, 42

# ---------- bits: loops over the bits of a number, where C compilers have passes of their own ----------
def bits(r, n):
    out = []
    t = r.choice(['uint'] * 5 + ['int', 'int', 'ulong', 'ulong', 'long', 'ushort', 'ushort', 'byte', 'byte', 'short', 'sbyte'])
    w = {'uint': 32, 'int': 32, 'ulong': 64, 'long': 64, 'ushort': 16, 'short': 16, 'byte': 8, 'sbyte': 8}[t]
    def lit(v):
        v &= (1 << w) - 1
        if t[0] != 'u' and t != 'byte' and v >> (w - 1): v -= 1 << w
        if t == 'int': return str(v) if v > -2**31 else '(-2147483647 - 1)'
        if t == 'uint': return f'{v}u'
        if t == 'ulong': return f'{v}uL'
        if t == 'long': return f'{v}L' if v > -2**63 else '(-9223372036854775807L - 1L)'
        return f'({t})({v})'
    c1 = lambda e: e if w >= 32 else f'({t})({e})'
    polys = {8: [0x07, 0x31, 0x8C, 0x9B, 0xD5], 16: [0x1021, 0x8408, 0x8005, 0xA001, 0x3D65], 32: [0xEDB88320, 0x04C11DB7, 0x82F63B78, 0x1EDC6F41, 0x741B8CD7], 64: [0x42F0E1EBA9EA3693, 0xC96C5795D7870F42, 0xD800000000000000, 0x9A6C9329AC4BC9B5]}
    poly = r.choice(polys[w]) if r.random() < .75 else r.getrandbits(w)
    top = lit(1 << r.choice([w - 1, w - 1, w - 1, w - 2, 7]))
    one, zero = lit(1), lit(0)
    def round_(c, d):
        right = r.random() < .55
        sh = r.choice([1, 1, 1, 1, 1, 2, 3])
        by = lit(sh)
        test = f'({c} & {one if right else top})' if r.random() < .75 or not d else f'(({c} ^ {d}) & {one if right else top})'
        on = f'{test} != {zero}' if r.random() < .7 else f'{test} == {one if right else top}'
        go = f'({c} {">>" if right else "<<"} {by})'
        op = r.choice(['^', '^', '^', '^', '^', '|', '+', '-', '&'])
        k = r.random()
        if k < .3: a = f'{c} = {on} ? {c1(f"{go} {op} {lit(poly)}")} : {c1(go)};'
        elif k < .5: a = f'if ({on}) {{ {c} = {c1(f"{go} {op} {lit(poly)}")}; }} else {{ {c} = {c1(go)}; }}'
        elif k < .65: v = f'z{r.randrange(9999)}'; a = f'bool {v} = {on}; {c} {">>" if right else "<<"}= {by}; if ({v}) {{ {c} {op}= {lit(poly)}; }}'
        elif k < .75: a = f'{c} = {c1(f"{go} ^ ({lit(poly)} & ({zero} - {test}))")};' if w >= 32 else f'{c} = {c1(f"{go} ^ {c1(f"{lit(poly)} & {c1(f"{zero} - {c1(test)}")}")}")};'
        elif k < .85: a = f'if ({on}) {{ {c} {op}= {lit(poly)}; }} {c} = {c1(go)};'
        elif k < .93: a = f'{c} ^= {c1(f"{c} {r.choice(["<<", ">>"])} {lit(r.randrange(1, w))}")}; {c} {r.choice(["+=", "*=", "^="])} {lit(poly)};'
        else: a = f'o += ({c} & {one}) != {zero} ? 1 : 0; {c} >>= {one};'
        if d and r.random() < .7: a += f' {d} {r.choice([">>=", "<<="])} {by};'
        if r.random() < .12: a += r.choice([' o++;', f' o += k;', f' o ^= (int){c};', f' if ({c} == {zero}) {{ break; }}', f' if ({c} == {lit(poly)}) {{ continue; }}', f' try TI[k & 7] = (int){c};', ' last_ = k;'])
        return a
    def rounds(c, d):
        m = r.choice([8, 8, 8, 8, 8, 16, 32, w, w, 7, 9, 4, 5, 1, 64])
        end = r.choice([str(m)] * 8 + ['(gx & 15)', 'len(A) * 2', '(T + 6)'])
        k = r.random()
        b = round_(c, d)
        if k < .55: return f'for (int k = 0; k < {end}; k++) {{ {b} }}'
        if k < .7: return f'for (int k = {end}; k > 0; k--) {{ {b} }}'
        if k < .77: return f'for (int k = {m} - 1; k >= 0; k--) {{ {b} }}'
        if k < .84: return f'for (int k = 1; k <= {m}; k++) {{ {b} }}'
        if k < .9: return f'for (int k = 0; k < {m}; k += 2) {{ {{ {b} }} {{ {round_(c, d)} }} }}'
        if k < .95: return f'{{ int k = {m}; while (k > 0) {{ k--; {b.replace("continue;", "o++;")} }} }}'
        return f'for (int k = 0; k < {m // 4 + 1}; k++) {{ {{ {b} }} {{ {b} }} }}'
    cast = lambda e: f'({t})({e})' if t != 'int' else e
    start = r.choice(['N', 'N', 'N ^ T', 'gx', '-1', '0', 'N * 31 + T'])
    k = r.random()
    if k < .35:                                         # a table, and a sum with it
        g = f'TB{n}'
        size = r.choice([256, 256, 256, 16, 100])
        fill = f'for (int i = 0; i < {r.choice([str(size), f"len({g})"])}; i++) {{ {t} c = {cast(r.choice(["i", "i", "i << 8", f"i * {r.randrange(1, 70000)}"]))}; {rounds("c", "")} try {g}[i] = c; }}'
        use = f'{t} s = {cast(start)}; for (int i = 0; i < len(BB); i++) {{ s = {c1(f"(s >> {lit(min(8, w - 1))}) ^ (try {g}[((int)s ^ (int)(try BB[i]) ^ i) & {15 if size < 256 else 255} % {size}])")}; }} o ^= (int)s;'
        look = f'for (int i = 0; i < len({g}); i++) {{ o = o * 31 + (int)(try {g}[i]); }}'
        out.append(f'{t} {g}[{size}]; int c{n}() {{ int o = 0; {fill} {use} {look} return o; }}')
    elif k < .7:                                        # over some bytes
        d = r.random() < .4
        inner = rounds('c', 'd' if d else '')
        load = f'{t} d = {cast("(int)(try v[i]) + i")};' if d else ''
        mix = '' if d and r.random() < .5 else f'c ^= {cast(r.choice(["(int)(try v[i])", "((int)(try v[i]) + i)", "((int)(try v[i]) + i * 77) << 8", f"((int)(try v[i]) + i) << {max(0, min(w, 32) - 8)}"]))};'
        out.append(f'int c{n}(const byte[] v) {{ int o = 0; {t} c = {cast(start)}; for (int i = 0; i < len(v); i++) {{ {load} {mix} {inner} }} return o * 31 + (int)c{" + (int)(c >> 32uL)" if t == "ulong" else ""}; }}')
        return prove_run.Case('bits', ' '.join(out), f'try c{n}(BB)', False)
    else:
        seq = ' '.join(rounds('c', '') for _ in range(r.randrange(1, 4)))
        out.append(f'int c{n}() {{ int o = 0; {t} c = {cast(start)}; {t} e = {cast("N + 1")}; {seq} {rounds("e", "")} for (int q = 0; q < 3; q++) {{ {rounds("e", "c") if r.random() < .5 else "o++;"} }} return o * 31 + (int)c + (int)e * 7; }}')
    return prove_run.Case('bits', ' '.join(out), f'try c{n}()', False)

# ---------- calls: functions that call each other some levels deep and rely on what they are given and get back ----------
def calls(r, n):
    """some functions, the last calls the ones before; most calls are given small numbers, a few anything"""
    out, sigs = [], []
    small = ['0', '1', '2', '3', '(T & 3)', '(gx & 3)', 'min(gx, 3)', 'len(A) - 1', '(N & 1)', 'try K[T]', '(int)(try KB[T])']
    def num(names, d=0):
        k = r.random()
        if names and k < .45: x = r.choice(names); return r.choice([x, x, x, f'({x} & 3)', f'({x} ^ 1)', f'(3 - {x})', f'({x} + 1)', f'({x} - 1)', f'(-{x})', f'({x} % 4)', f'({x} / 2)', f'({x} * 2)', f'min({x}, 3)', f'max({x}, 0)', f'({x} | 1)', f'({x} >> 1)', f'(3 - ({x} & 3))'])
        if k < .92 or d > 2: return r.choice(small)
        if k < .94: return 'N'
        g = [s for s in sigs if s[1] == 'int']
        return call(r.choice(g), names, d + 1) if g else '2'
    def view(own):
        return r.choice(own + ['A', 'A', 'GA', 'GA', 'A[1:]', 'GA[:4]', 'M[1]', 'GA[T:T + 2]', 'A[:(gx & 3) + 1]', 'K' if own is not None else 'A'])
    def call(s, names, d=0, own=()):
        a = []
        for t in s[2]:
            if t == 'int': a.append(num(names, d + 1))
            elif t == 'byte': a.append(f'(byte)({num(names, d + 1)})')
            elif t == 'long': a.append(f'(long)({num(names, d + 1)})')
            elif t == 'const int[]': a.append(view(list(own)))
            elif t == 'int[]': a.append(r.choice(['A', 'GA', 'A[1:]', 'M[2]', 'GA[:4]', 'GA[T:]']))
            elif t == 'int&': a.append(r.choice(['gx', 'P.x', 'A[1]', 'gx', 'o' if own is not None and d == 0 else 'gx', 'GA[3]']))
            elif t == 'O@': a.append(r.choice(['H', 'H', 'H2', 'try new O', 'HA[1]', 'null' if r.random() < .3 else 'H']))
            elif t == 'S': a.append(r.choice(['P', 'Q']))
        c = f'{s[0]}({", ".join(a)})'
        return f'({c} catch {r.randrange(-1, 5) if s[1] == "int" else "(byte)3" if s[1] == "byte" else "true"})' if r.random() < .15 else f'(try {c})'
    for k in range(r.randrange(3, 7)):
        ret = r.choice(['int'] * 6 + ['byte', 'bool'])
        ps = [r.choice(['int'] * 8 + ['byte', 'long', 'const int[]', 'const int[]', 'int[]', 'int&', 'O@', 'S']) for _ in range(r.randrange(1, 4))]
        name = f'f{n}_{k}'
        names = [f'p{i}' if t == 'int' else f'(int)p{i}' for i, t in enumerate(ps) if t in ('int', 'byte', 'long')] + [f'p{i}' for i, t in enumerate(ps) if t == 'int&'] + [f'p{i}.x' for i, t in enumerate(ps) if t == 'S']
        plain = [f'p{i}' for i, t in enumerate(ps) if t == 'int']
        views = [f'p{i}' for i, t in enumerate(ps) if t.endswith('[]')]
        objs = [f'p{i}' for i, t in enumerate(ps) if t == 'O@']
        mut = [f'p{i}' for i, t in enumerate(ps) if t == 'int[]']
        recursive = r.random() < .15
        me = (name, ret, ps)
        nloc = [0]
        def stat(d, names):
            q = r.random()
            x = num(names)
            if q < .22: return f'o += try {r.choice(["A", "GA", "M[1]", "K"] + views * 3)}[{x}];'
            if q < .28: return f'o += {r.choice(["100 / " + x, "77 % " + x, "get_int(BB, " + x + " * 4)", "sum1(A[" + x + ":])", "sum1(A[:" + x + "])"])} catch 3;'
            if q < .33: return f'try {r.choice(["A", "GA"] + mut * 3)}[{x}] = {num(names)};'
            if q < .37 and views: v = r.choice(views); return r.choice([f'o += {v}[len({v}) - 1] catch 2;', f'for (int q = 0; q < len({v}); q++) {{ o += try {v}[q]; }}', f'if (len({v}) > 2) {{ o += try {v}[2]; }}', f'o += try sum1({v}[1:]);'])
            if q < .42 and objs: h = r.choice(objs); return r.choice([f'o += try {h}.v;', f'try {h}.x = {x};', f'if (alive({h})) {{ o += try {h}.a[1]; }}', f'o += try sum1({h}.a);'])
            if q < .52 and plain: v = r.choice(plain); return f'if ({v} {r.choice(["<", ">", "<=", ">=", "=="])} {r.randrange(0, 4)}) {{ {r.choice(["return " + back(names) + ";", stat(d + 1, names)])} }}'
            if q < .58: return r.choice(['gx = 3;', 'gx = N;', 'gx = gx & 1;'] + [f'{p} = {num(names)};' for p in plain] + [f'{p}++;' for p in plain])
            if q < .68 and d < 2:
                i = f'i{d}'
                return f'for (int {i} = {r.choice(["0", "0", "1"] + plain)}; {i} {r.choice(["<", "<", "<="])} {r.choice(["4", "3", "T"] + [f"min({p}, 4)" for p in plain] + [f"len({v})" for v in views])}; {i}++) {{ {stat(d + 1, names + [i] * 3)} {stat(d + 1, names + [i] * 3)} }}'
            if q < .72 and d == 0: return f'parallel for (int z = 0; z < 4; z++) {{ try GA[z] = {call(r.choice(pure), ["z"]) if pure else "z"}; }}'
            if q < .76 and d < 2: nloc[0] += 1; v = f'y{nloc[0]}'; return f'int {v} = {x}; {stat(d + 1, names + [v] * 3)}'
            if q < .80 and recursive and plain: return f'if ({plain[0]} > 0) {{ o += {call(me, [plain[0] + " - 1"], 0, views)} & 7; }}' if ret == 'int' else ''
            if sigs:
                s = r.choice(sigs); c = call(s, names, 0, views)
                if s[1] == 'int': return r.choice([f'o += {c};', f'o += try A[{c}];', f'o += try A[{c}];', f'o += 9 / {c} catch 1;', f'if ({c} > 1) {{ {stat(d + 1, names)} }}' if d < 2 else 'o++;', f'{c[1:-1]};' if c.startswith('(try') else f'o += {c};', f'try A[{c}] = {x};'])
                if s[1] == 'byte': return f'o += try A[(int){c}];'
                return f'if ({c}) {{ {stat(d + 1, names) if d < 2 else "o++;"} }}'
            return 'o++;'
        def back(names):
            x = num(names)
            return x if ret == 'int' else f'(byte)({x})' if ret == 'byte' else f'{x} {r.choice(["<", ">", "=="])} 2'
        pure = [s for s in sigs if s[3] and all(t in ('int', 'byte', 'long') for t in s[2])]
        plainly = r.random() < .3
        if plainly: body = f'return {r.choice([back(names), "K[" + num(names) + "] catch 1" if ret == "int" else back(names), "p0 > 3 ? 3 : p0 < 0 ? 0 : p0" if ps[0] == "int" and ret == "int" else back(names)])};'
        else: body = f'int o = 0; {" ".join(stat(0, names) for _ in range(r.randrange(1, 5)))} sink += o; return {back(names)};'
        if plainly and re.search(r'\b(gx|A|o)\b', body) and ('&' in ''.join(ps) or 'f' in body.replace('fail', '')): plainly = False
        dep = 'depth(5) ' if recursive else 'inline ' if r.random() < .12 else ''
        out.append(f'{dep}{ret} {name}({", ".join(f"{t} p{i}" for i, t in enumerate(ps))}) {{ {body} }}')
        sigs.append((name, ret, ps, plainly and not recursive))
    long_ = ''
    if r.random() < .06:                                # one that is too much to prove: what it gives to others can be anything
        k = 45
        long_ = f'try f{n}_long(3); '
        out.append(f'int f{n}_long(int n) {{ int o = 0; {" ".join(f"int v{i} = 0;" for i in range(k))} for (int q = 0; q < 50; q++) {{ {" ".join(f"v{i} = v{i - 1};" for i in range(k - 1, 0, -1))} v0 = n; o += v44; }} int w = N; {" ".join(f"print({c});" if s[1] != "bool" else f"if ({c}) {{ o++; }}" for s in sigs for c in [call(s, ["N", "w"], 0, ())])} return o; }}')
    top = long_ + ' '.join(f'o += {c} ? 1 : 0;' if s[1] == 'bool' else f'o = o * 3 + (int){c};' for s in r.choices(sigs[-3:], k=2) for c in [call(s, [], 0, ())])
    out.append(f'int c{n}() {{ int o = 0; {top} return o; }}')
    return prove_run.Case('calls', ' '.join(out), f'try c{n}()', False)

if __name__ == '__main__':
    cb, seed, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    kind = os.environ.get('KIND', '')
    r = random.Random(seed)
    cases = make_loops(seed, count) if kind == 'loop' else [bits(r, n) for n in range(count)] if kind == 'bits' else ticks_(seed, count) if kind == 'tick' else [calls(r, n) for n in range(count)] if kind == 'calls' else make(seed, count, kind)
    lim = int(os.environ.get('LIMIT', '0'))
    if lim: cases = cases[:lim]
    if kind == 'loop': os.environ['CBANG_BUDGET'] = '4000'
    if kind == 'tick': os.environ['SIZE'] = '1'; os.environ['CBANG_BUDGET'] = '20000'
    prove_run.run_cases(cb, cases, loop_program if kind == 'loop' else tick_program if kind == 'tick' else program, sys.argv[4:] or ['test', '0'])
