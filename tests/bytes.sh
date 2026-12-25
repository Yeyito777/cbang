#!/bin/sh
# find, find_any, skip, count, equal, equal_nocase, compare, starts_with and ends_with, against loops that do the same.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
d=$(mktemp -d "${TMPDIR:-/tmp}/cbang-bytes.XXXXXX")
trap 'rm -rf "$d"' EXIT
mkdir "$d/changeable"
cat > "$d/changeable/main.cbang" <<'C'
byte a[600]; byte b[600];
int seed = 7; int wrong; int tests;
int next(int n) { seed = (seed * 1103515 + 12345) & 0x7fffffff; return (seed >> 8) % n catch 0; }
bool has(const byte[] s, int x) { for (int i = 0; i < len(s); i++) { if (try s[i] == x) { return true; } } return false; }
int low(int x) { return x >= 'A' && x <= 'Z' ? x + 32 : x; }
int s_find(const byte[] v, int x, int from) { for (int i = from; i >= 0 && i < len(v); i++) { if (try v[i] == x) { return i; } } return -1; }
int s_text(const byte[] v, const byte[] t, int from) {
    for (int i = from; i >= 0 && i + len(t) <= len(v); i++) {
        bool same = true;
        for (int k = 0; k < len(t) && same; k++) { same = try v[i + k] == try t[k]; }
        if (same) { return i; }
    }
    return -1;
}
int s_any(const byte[] v, const byte[] s, int from, bool want) { for (int i = from; i >= 0 && i < len(v); i++) { if (try has(s, try v[i]) == want) { return i; } } return -1; }
int s_count(const byte[] v, int x) { int n; for (int i = 0; i < len(v); i++) { if (try v[i] == x) { n++; } } return n; }
int s_compare(const byte[] v, const byte[] w, bool fold) {
    for (int i = 0; i < len(v) && i < len(w); i++) {
        int x = try v[i]; int y = try w[i];
        if (fold) { x = try low(x); y = try low(y); }
        if (x != y) { return x < y ? -1 : 1; }
    }
    return len(v) == len(w) ? 0 : len(v) < len(w) ? -1 : 1;
}
void is(bool ok, int what) { tests++; if (!ok) { wrong++; if (wrong < 20) { print("wrong", what, seed); } } }
void round(const byte[] v, const byte[] w, const byte[] s, int x, int from) {
    try is(find(v, x) == try s_find(v, x, 0), 1);
    try is(find(v, x, from) == try s_find(v, x, from), 2);
    try is(find(v, s) == try s_text(v, s, 0), 3);
    try is(find(v, s, from) == try s_text(v, s, from), 4);
    try is(find_any(v, s) == try s_any(v, s, 0, true), 5);
    try is(find_any(v, s, from) == try s_any(v, s, from, true), 6);
    int k = try s_any(v, s, from < 0 ? 0 : from, false);
    try is(skip(v, s, from) == (k < 0 ? len(v) : k), 7);
    try is(count(v, x) == try s_count(v, x), 8);
    try is(equal(v, w) == (try s_compare(v, w, false) == 0), 9);
    try is(compare(v, w) == try s_compare(v, w, false), 10);
    try is(equal_nocase(v, w) == (try s_compare(v, w, true) == 0), 11);
    try is(starts_with(v, w) == (len(v) >= len(w) && try s_text(v, w, 0) == 0), 12);
    try is(ends_with(v, w) == (len(v) >= len(w) && try s_text(v, w, len(v) - len(w)) == len(v) - len(w)), 13);
}
/* sets that the compiler knows: written down, or a constant table */
const byte BLANK[] = " \t\n\f\r";
const byte SOME[] = { 0, 'A', 'B', 63, 64, 127, 128, 0xff };
const byte FEW[8] = { 'A', [3] = 'C', 'D' };
const byte PADDED[7] = "ABC";
void with(const byte[] v, const byte[] s, int from, int any, int not) {
    try is(any == try s_any(v, s, from, true), 14);
    int k = try s_any(v, s, from < 0 ? 0 : from, false);
    try is(not == (k < 0 ? len(v) : k), 15);
}
void known(const byte[] v, int from) {
    try with(v, BLANK, from, find_any(v, BLANK, from), skip(v, BLANK, from));
    try with(v, SOME, from, find_any(v, SOME, from), skip(v, SOME, from));
    try with(v, FEW, from, find_any(v, FEW, from), skip(v, FEW, from));
    try with(v, PADDED, from, find_any(v, PADDED, from), skip(v, PADDED, from));
    try with(v, " \t\n\x0c\r\0\xfF\x80", from, find_any(v, " \t\n\x0c\r\0\xfF\x80", from), skip(v, " \t\n\x0c\r\0\xfF\x80", from));
    try with(v, BLANK, 0, find_any(v, " \t\n\f\r"), skip(v, " \t\n\f\r"));
    try is(find_any(v, "ABCDE") == try s_any(v, "ABCDE", 0, true), 16);
}
void init() { }
int ticks;
void tick() {
    ticks++;
    int letters = ticks % 4 == 0 ? 256 : ticks % 4 == 1 ? 2 : 5;
    int base = ticks % 3 == 0 ? 0 : 'A';
    for (int i = 0; i < 600; i++) { try a[i] = (byte)(base + try next(letters)); try b[i] = try a[i]; }
    for (int r = 0; r < 40; r++) {
        int at = try next(40); int n = try next(r % 4 == 0 ? 500 : 40);
        int k = try next(3) == 0 ? try next(9) : at;
        int m = try next(3) == 0 ? try next(40) : n;
        if (try next(4) == 0) { int z = try next(600); try b[z] = (byte)(try b[z] ^ 32); }
        int s = try next(500);
        try round(a[at:at + n], b[k:k + m], a[s:s + try next(8)], base + try next(letters), try next(60) - 5);
    }
    for (int r = 0; r < 20; r++) { int at = try next(300); try known(a[at:at + try next(300)], try next(60) - 5); }
    for (int i = 0; i < 600; i++) { try b[i] = try next(30) == 0 ? (byte)(try next(256)) : try BLANK[try next(5)]; }
    for (int r = 0; r < 20; r++) { int at = try next(300); try known(b[at:at + try next(300)], try next(60) - 5); }
    if (ticks == 60) { print(wrong, tests > 30000); }
    if (ticks == 60) {
        byte name[16];
        copy(name, "wizard");
        print(equal(name, "wizard"), try equal(name[0:6], "wizard"), starts_with(name, "wiz"), ends_with("a.html", ".html"), equal_nocase("Content-Type", "content-tYPE"), equal_nocase("a[", "A{"));
        print(find("a=b", '='), find("abc", 'z'), find("one two two", "two"), find("one two two", "two", 5), find("abc", ""), find("", ""), find("", 'a'), find("abc", 300), find("abc", 'c', 9));
        print(skip("  \t x", " \t"), skip("    ", " "), find_any("text <b>", "<&"), find_any("text", "<&>\"'"), count("banana", 'a'), compare("a", "ab"), compare("b", "ab"), compare("a", "a"));
    }
}
C
"$CB" "$d" --headless --ticks 60 >"$d/out" 2>"$d/err" || { cat "$d/err"; exit 1; }
cat > "$d/expected" <<'E'
0 true
false true true true true false
1 -1 4 8 0 0 -1 -1 -1
4 4 5 -1 3 -1 1 0
E
diff -u "$d/expected" "$d/out" || { cat "$d/err"; exit 1; }

# a function of the program's own with such a name is the one that is called; what does not fit is said
cat > "$d/changeable/main.cbang" <<'C'
struct T { int x; }
int find(int a, int b) { return a * b; }
module M { pub int compare(int a) { return a + 1; } pub int both() { return try compare(3) + (equal("a", "a") ? 10 : 0); } }
void init() { }
void tick() { print(try find(6, 7), try M::both(), compare("a", "b"), count(T), count("aa", 'a')); }
C
[ "$("$CB" "$d" --headless --ticks 1 2>/dev/null)" = "42 14 -1 0 2" ] || { echo "names"; exit 1; }
refuse() {
    printf 'void init() { }\nvoid tick() { int xs[3]; byte t[4]; %s }\n' "$2" >"$d/changeable/main.cbang"
    out=$("$CB" check "$d" 2>&1) && { echo "accepted: $2"; exit 1; }
    printf '%s\n' "$out" | grep -F -q -- "$1" || { printf 'missing %s in\n%s\n' "$1" "$out"; exit 1; }
}
refuse 'argument 1 of find must be const byte[], not int[3]' 'find(xs, 3);'
refuse 'find takes bytes and the byte or the text to look for' 'find(t);'
refuse 'argument 2 of equal must be const byte[], not int' 'equal(t, 3);'
refuse 'find_any takes bytes and a set of bytes' 'find_any(t, "ab", 1, 2);'
refuse 'compare takes two views of bytes' 'compare(t);'
refuse '\x takes two hex digits' 'equal(t, "\x4");'
refuse 'count takes the name of a struct, or bytes and the byte to count' 'count(t, 1, 2);'
echo "bytes: ok"
