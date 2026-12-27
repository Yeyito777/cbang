#!/bin/sh
# Unsafe code: pointers, C functions and unchecked work; what stays an error; the permission; a swap while it runs.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-unsafe.XXXXXX")
mkdir "$d/changeable"
main=$d/changeable/main.cbang
pid=
stop() {
    if [ -n "$pid" ]; then
        "$CB" quit "$d" >/dev/null 2>&1 || :
        wait "$pid" || :
        pid=
    fi
}
trap 'stop; rm -rf "$d"' EXIT
start() {
    "$CB" "$d" --headless --paused "$@" >"$d/out" 2>"$d/err" &
    pid=$!
    i=0
    until "$CB" status "$d" >/dev/null 2>&1; do
        i=$((i+1))
        if [ "$i" -gt 300 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$d/err"; exit 1; fi
        sleep .05
    done
}
has() { printf '%s\n' "$1" | grep -F -q -- "$2" || { printf 'missing %s in\n%s\n' "$2" "$1"; exit 1; }; }
# what comes before init, what is in it, and a part of the message
reject() {
    printf '%s\nvoid init() { %s } void tick() {}\n' "$1" "$2" > "$main"
    if out=$("$CB" check "$d" 2>&1); then echo "unexpectedly accepted: $1 $2"; exit 1; fi
    has "$out" "$3"
}
accept() {
    printf '%s\nvoid init() { %s } void tick() {}\n' "$1" "$2" > "$main"
    out=$("$CB" check "$d" 2>&1) || { echo "unexpectedly refused: $1 $2"; echo "$out"; exit 1; }
}

# pointers are followed and made in unsafe code only
reject '' 'int a; int* p = &a;' 'belongs in unsafe code'
reject '' 'int a = 1; print((long)&a);' 'belongs in unsafe code'
reject 'int* p;' 'p++;' 'pointer arithmetic belongs in unsafe code'
reject 'int* p;' 'p -= 2;' 'pointer arithmetic belongs in unsafe code'
reject 'int* p;' 'p = p + 1;' 'pointer arithmetic belongs in unsafe code'
reject 'int* p; int* q;' 'print(p - q);' 'pointer arithmetic belongs in unsafe code'
accept 'int* p; int* q;' 'int a[3]; unsafe { q = a; } p = q; print(p == q, p != null); unsafe { p++; p -= 1; p = q + 1; print(p - q); }'
reject 'int* p;' 'print(p[0]);' 'belongs in unsafe code'
reject 'struct A { int n; A* next; } A* first;' 'print(first.next.n);' 'belongs in unsafe code'
reject 'struct A { int n; } A* first;' 'free first;' 'belongs in unsafe code'
reject 'int* p;' 'p = new int[4];' 'belongs in unsafe code'
reject 'int* p;' 'unsafe { p = new long[4]; }' 'cannot assign'
reject 'int* p;' 'unsafe { p = new int[1.5]; }' 'whole number'
reject 'int* p;' 'unsafe { p = resize(p, 1); }' 'growable'
accept 'struct A { int n; A* next; } A* first;' 'A* p = first; if (p != null) { p = first; } byte b; int k = 3; print(k > 2 ? b : k, k > 2 ? k : b, "a"[k] catch 300);'
accept 'struct A { int n; A* next; } A* first; int f(A* p) { return p == null ? 0 : 1; }' 'A a; a.next = null; print(try f(first), first == null);'
reject 'unsafe int f() { return 1; }' 'print(f());' 'calling f belongs in unsafe code'
reject 'extern int getpid();' 'print(getpid());' 'calling getpid belongs in unsafe code'
# what the types still say
reject 'int g;' 'unsafe { float* p = &g; }' 'float*'
reject 'const int G = 3;' 'unsafe { int* p = &G; }' 'has an address'
reject 'void f(const int[] a) { unsafe { int* p = a; } }' '' 'int*'
reject 'void f(const int[] a) { unsafe { const int* p = a; p[0] = 1; } }' '' 'const'
reject '' 'unsafe { long x = 1; void* p = (void*)x; print(p[0]); }' 'void*'
reject '' 'unsafe { int x = 1; print(*x); }' 'follows a pointer'
reject '' 'unsafe { int a[3]; int* p = a; p *= 2; }' 'cannot be applied'
reject 'struct A { int n; } struct B { int n; }' 'unsafe { A a; B* p = &a; }' 'B*'
# an unsafe function has no way to fail
reject 'int g() { return 1; } unsafe int f() { return try g(); }' '' 'cannot fail'
reject 'error Bad; unsafe int f() { fail Bad; }' '' 'cannot fail'
reject 'int g() { return 1; } unsafe int f() { return g(); }' '' 'can fail'
reject 'int s; unsafe void f() { parallel for (int i = 0; i < 4; i++) { } }' '' 'parallel can fail'
reject 'unsafe void other() { } unsafe bool cbang_restore() { return true; }' '' 'must be an ordinary function'
reject 'extern void f() = "a b";' '' "C's own name"
reject 'extern int getppid(); extern long getppid();' '' 'extern getppid is something else in main.cbang, line 1'
reject 'extern int getppid(); module M { extern long getppid(); }' '' 'extern getppid is something else'
accept 'extern int getppid(); extern int getppid(); module M { extern int getppid(); extern long mine(ulong x) = "__builtin_ctzl"; } extern int __builtin_ctzl(ulong x); extern int __builtin_ctzl(ulong x);' 'unsafe { print(getppid() > 0, __builtin_ctzl(8uL)); }'
reject 'int getppid() { return 1; } extern int getppid();' '' 'defined twice'
# what is plainly inside an array needs no try; what is not does
reject 'int a[8]; int n;' 'print(a[n & 8]);' 'indexing can fail'
reject 'int a[8]; int n;' 'print(a[n % 8]);' 'indexing can fail'
reject 'int a[8]; int n;' 'print(a[(n & 7) - 1]);' 'indexing can fail'
reject 'int a[255]; byte n;' 'print(a[n]);' 'indexing can fail'
reject 'int a[8]; int n;' 'print(a[min(n, 7)]);' 'indexing can fail'
reject 'int a[8]; uint n;' 'print(a[(n & 7u) - 1]);' 'indexing can fail'
reject 'int a[8]; int n;' 'print(a[n >> 29]);' 'indexing can fail'
reject 'int a[300]; int n;' 'print(a[(sbyte)(n & 255)]);' 'indexing can fail'
reject 'int a[8]; long n;' 'print(a[(int)(n & 0x100000007L)]);' 'indexing can fail'
reject 'const int A = B; const int B = A;' '' 'needs its own value'
reject 'unsafe int n;' '' 'is for functions'
reject 'link "a b";' '' 'name of a library'
reject 'extern int f(int[] a);' '' 'C takes a pointer and a length'
reject '' 'unsafe byte b[4];' 'belongs in unsafe code'
reject '' 'unsafe { unsafe int n = 3; }' 'is given a value'
reject 'unsafe void init2() { }' 'init2();' 'belongs in unsafe code'
# the words are still names
accept 'struct link { int n; } int unsafe; int extern(int link) { return link; }' 'unsafe = 3; unsafe += try extern(unsafe); print(unsafe);'
accept 'int a; int b;' 'int c = a * b; print(c, 4 & 6);'

cat > "$main" <<'X'
link "m";
extern int getpid();
extern double cbrt(double x);
extern int snprintf(byte* dst, long n, const byte* format, ...);
extern void* memcpy(void* dst, const void* src, long n);
extern long strlen(const byte* s);
extern void* malloc(long n);
extern void c_free(void* p) = "free";
extern int __builtin_ctz(int n);
struct Node { int value; Node@ next; float w[4]; byte name[16]; }
struct Pair { int a; long b; }
Pair pairs[8];
int grown[*];
int numbers[1000];
long kept;
int ticks;

unsafe int sum(const int* p, int n) {
    int s = 0;
    const int* end = p + n;
    while (p < end) { s += *p; p++; }
    return s;
}
unsafe void bump(Pair* p, int by) { p.a += by; p.b = (long)p.a * 2; }
unsafe Pair both(int a) { Pair p; p.a = a; p.b = a + 1; return p; }
depth(5000) unsafe int fib(int n) { if (n < 2) { return n; } return fib(n - 1) + fib(n - 2); }
unsafe int div(int a, int b) { int r = 9; r %= 5; r /= 4; return a / b * r + a % 7; }
unsafe int caught(int[] a, int i) { return a[i] catch -7; }
unsafe int trunc_(double d) { return (int)d; }
int ordinary(int i) { if (i > 3) { fail OutOfBounds; } return i; }
unsafe int careful(int i) { return ordinary(i) catch -1; }
int mixed(int i) {
    int r = 0;
    unsafe { r = sum(&numbers[i], 3); if (r > 1000) { fail TooBig; } r += try ordinary(2); }
    return r;
}

void init() {
    for (int i = 0; i < 1000; i++) { try numbers[i] = i; }
    for (int i = 0; i < 300; i++) { try push(grown, i * 2); }
    unsafe {
        print("sum", sum(numbers, 1000), sum(&numbers[10], 2));
        for (int i = 0; i < 8; i++) { bump(&pairs[i], i); }
        print("pairs", pairs[3].a, pairs[3].b, pairs[7].b);
        Pair* p = pairs;
        p += 5;
        print("step", p.a, p - &pairs[0], p[-1].a, (p - 2).a, p == &pairs[5], p != null);
        Pair q = both(9);
        print("struct", q.a, q.b, sizeof(Pair), sizeof(int), sizeof(Pair*), sizeof(Node@));
        print("fib", fib(20), div(7, 2), caught(numbers, 5), caught(numbers, 1000), trunc_(-3.9d), careful(2), careful(9));
        print("grown", grown[299]);
        int* g = &grown[17];
        *g = 5;
        print("grown", grown[17], *g);
        Node@ n = try new Node;
        Node* np = (Node*)n;
        np.value = 41; np.w[2] = 1.5; np.name[0] = 'x';
        n.value++;
        print("node", try n.value, np.w[2], np.name[0], (Node*)np.next == null || true);
        long bits = 0;
        double d = 1.5d;
        bits = *(long*)&d;
        print("bits", bits == 0x3FF8000000000000L);
        byte text[32];
        int len = snprintf(text, sizeof(byte) * 32, "%d %s %.2f %ld", 42, "abc", 1.25, 5000000000L);
        print("printf", text, len, strlen(text));
        unsafe byte raw[64];
        memcpy(raw, text, 32);
        print("raw", raw[0], raw[3]);
        print("c", cbrt(8.0d), getpid() > 0, __builtin_ctz(8));
        void* gone = malloc(100);
        c_free(gone);
        kept = (long)malloc(16);
        long* m = (long*)kept;
        m[0] = 7; m[1] = 8;
        int** pp; int* one = &numbers[4]; pp = &one; **pp = 77;
        print("indirect", numbers[4], sizeof(int**));
        print("address", (void*)4294967297L);
        int* absent = (try ordinary(1)) == 1 ? null : null;
        int* fallback = ((ordinary(5) == 1) ? null : null) catch one;
        print("nulls", absent == (true ? null : null), (int*)(try null) == absent, fallback == one);
        int grid[3][4];
        (*(grid + 1))[2] = 47;
        print("rows", (grid + 2) - grid, (grid + 2)[-1][2], grid[1][2]);
    }
    unsafe { int* e = numbers + 9; print("array", *e, e - numbers, *(e - 2), e > numbers, numbers == &numbers[0]); }
    print("mixed", try mixed(0), mixed(997) catch -5, mixed(500) catch -6);
}
void tick() {
    ticks++;
    unsafe {
        long* m = (long*)kept;
        m[0] += 1;
        print("tick", ticks, m[0], m[1]);
    }
}
X
for cc in cc clang; do
    command -v $cc >/dev/null 2>&1 || continue
    rm -rf "$d/binary"
    out=$(CBANG_CC=$cc "$CB" check "$d" 2>&1) || { echo "$out"; exit 1; }
    out=$(CBANG_CC=$cc "$CB" "$d" --headless --ticks 2 2>&1) && { echo "ran without permission: $out"; exit 1; }
    has "$out" '--allow unsafe'
    out=$(CBANG_CC=$cc "$CB" "$d" --headless --ticks 2 --allow unsafe 2>&1)
    has "$out" 'sum 499500 21'
    has "$out" 'pairs 3 6 14'
    has "$out" 'step 5 5 4 3 true true'
    has "$out" 'struct 9 10 16 4 8 8'
    has "$out" 'fib 6765 3 5 -7 -3 2 -1'
    has "$out" 'grown 598'
    has "$out" 'grown 5 5'
    has "$out" 'node 42 1.5 120 true'
    has "$out" 'bits true'
    has "$out" 'printf 42 abc 1.25 5000000000 22 22'
    has "$out" 'raw 52 97'
    has "$out" 'c 2 true 3'
    has "$out" 'indirect 77 8'
    has "$out" 'address 4294967297'
    has "$out" 'nulls true true true'
    has "$out" 'rows 2 47 47'
    has "$out" 'array 9 9 7 true true'
    has "$out" 'mixed 5 -5 -6'
    has "$out" 'tick 2 9 8'
done

# code, then a layout, changes under it while it runs; what C holds stays
start --allow unsafe
"$CB" step "$d" 1 >/dev/null
sed 's/m\[0\] += 1;/m[0] += 100;/' "$main" > "$main.n" && mv "$main.n" "$main"
"$CB" apply "$d" --quick >/dev/null
"$CB" step "$d" 1 >/dev/null
sed 's/^struct Pair { int a; long b; }/struct Pair { double front; int a; long b; }/; s/m\[1\]);/m[1], pairs[3].b, (\&pairs[3]).a, grown[17]);/' "$main" > "$main.n" && mv "$main.n" "$main"
"$CB" apply "$d" --quick >/dev/null
"$CB" step "$d" 1 >/dev/null
stop
out=$(cat "$d/out" "$d/err")
has "$out" 'tick 1 8 8'
has "$out" 'tick 2 108 8'
has "$out" 'tick 3 208 8 6 3 5'

# a program that runs without the permission takes no unsafe code
printf 'int n;\nvoid init() {}\nvoid tick() { n++; print("n", n); }\n' > "$main"
start
"$CB" step "$d" 1 >/dev/null
printf 'int n;\nvoid init() {}\nvoid tick() { unsafe { int* p = &n; *p += 10; } print("n", n); }\n' > "$main"
if out=$("$CB" apply "$d" --quick 2>&1); then echo "applied without permission: $out"; exit 1; fi
has "$out" '--allow unsafe'
"$CB" step "$d" 1 >/dev/null
stop
has "$(cat "$d/out" "$d/err")" 'n 2'
echo 'unsafe code passed'
