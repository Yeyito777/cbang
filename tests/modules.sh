#!/bin/sh
# Run from the repo root, with CBANG optionally pointing at another build.
set -eu
CB=${CBANG:-"$PWD/cbang"}
export CBANG_NO_BACKGROUND_BUILD=1
D=$(mktemp -d "${TMPDIR:-/tmp}/cbang-modules.XXXXXX")
mkdir "$D/changeable"
main="$D/changeable/main.cbang"
pid=
cleanup() {
    if [ -n "$pid" ]; then
        "$CB" quit "$D" >/dev/null 2>&1 || true
        wait "$pid" || true
    fi
    rm -rf "$D"
}
trap cleanup EXIT
reject() {
    cat > "$main"
    if "$CB" check "$D" >"$D/reject" 2>&1 || ! grep -F "$1" "$D/reject" >/dev/null; then
        echo "expected rejection containing '$1'" >&2
        cat "$D/reject" >&2
        exit 1
    fi
}
reject "private to module A" <<'EOF'
module A { int hidden; }
void init() { A::hidden = 4; }
void tick() {}
EOF
reject "private to module A" <<'EOF'
module A { const int hidden = 2; }
module B { int table[A::hidden]; }
void init() {}
void tick() {}
EOF
reject "private to module A" <<'EOF'
module A { void hide() {} }
module B { void run() { try A::hide(); } }
void init() {}
void tick() {}
EOF
reject "would hide a member" <<'EOF'
module A { void f(int x) {} int x; }
void init() {}
void tick() {}
EOF
reject "defined twice" <<'EOF'
module A {}
registry A { int f(); }
void init() {}
void tick() {}
EOF
reject "unknown registry" <<'EOF'
module A : Missing {}
void init() {}
void tick() {}
EOF
reject "must implement R::f" <<'EOF'
registry R { int f(); }
int f() { return 1; }
module A : R {}
void init() {}
void tick() {}
EOF
reject "must match R::f exactly" <<'EOF'
registry R { float f(int x); }
module A : R { int f(float y) { return 1; } }
void init() {}
void tick() {}
EOF
reject "must match R::f exactly" <<'EOF'
registry R { void f(int[] dst); }
module A : R { void f(const int[] dst) {} }
void init() {}
void tick() {}
EOF
reject "can fail" <<'EOF'
registry R { void f(); }
module A : R { void f() {} }
void init() {}
void tick() { R::f(0); }
EOF
reject "global 'A::state'" <<'EOF'
registry R { void f(); }
module A : R { int state; void f() { state++; } }
module B : R { void f() {} }
void init() {}
void tick() { parallel { try R::f(0); try R::f(1); } }
EOF

# Compatible root names, colliding members, file order, mutable views,
# read-only views, stable sort, catches, recursion limits and empty registry.
cat > "$main" <<'EOF'
const int N = R::count;
int module;
int registry;
int pub;
int cbm_1_A_x;
int cbm_1_A_get() { return 11; }
void init() {}
void tick() {
    byte dst[8];
    for (int i = 0; i < N; i++) {
        try R::put(i, "ok");
        int v = try R::get(i, dst);
        print(dst, v);
    }
    print(A::n, A::shown, try A::peek(), try cbm_1_A_get());
    R::put(-1, "") catch (e) { print("low", e); }
    R::get(N, dst) catch (e) { print("high", e); }
    Empty::run(0) catch (e) { print("empty", Empty::count, e); }
    Loop::run(0) catch (e) { print("loop", e); }
}
EOF
cat > "$D/changeable/modules.cbang" <<'EOF'
module A : R(2) {
    pub const int n = 4;
    pub int shown;
    int x = n;
    pub int peek() { return x; }
    int get(byte[] dst) { copy(dst, "A"); return try peek(); }
    void put(const byte[] src) { x += len(src); shown = try src[0]; }
}
module C : R {
    void put(const byte[] src) {}
    int get(byte[] dst) { copy(dst, "C"); return 3; }
}
module B : R {
    int x;
    int get(byte[] dst) { copy(dst, "B"); return x; }
    void put(const byte[] src) { x = len(src); }
}
registry R { int get(byte[] dest); void put(const byte[] source); }
registry Empty { void run(); }
registry Loop { void run(); }
module L : Loop { depth(3) void run() { try Loop::run(0); } }
EOF
"$CB" "$D" --headless --ticks 1 >"$D/log"
cat > "$D/expected" <<'EOF'
B 2
C 3
A 6
4 111 6 11
low OutOfBounds
high OutOfBounds
empty 0 OutOfBounds
loop DepthExceeded
EOF
diff -u "$D/expected" "$D/log"

# Keep the same running memory. Replace a registration, then change a
# qualified field type with an explicit migration of private state.
rm "$D/changeable/modules.cbang"
cat > "$main" <<'EOF'
registry Step { void advance(); }
module A : Step { int x = 10; void advance() { x++; } }
void init() {}
void tick() { try Step::advance(0); }
EOF
"$CB" "$D" --headless --paused >"$D/live" 2>&1 &
pid=$!
i=0
until "$CB" status "$D" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -gt 200 ] || ! kill -0 "$pid" 2>/dev/null; then cat "$D/live"; exit 1; fi
    sleep 0.05
done
step() {
    "$CB" step "$D" 1 >/dev/null
    "$CB" dump "$D" >"$D/dump"
    grep -F "A::x = $1" "$D/dump" >/dev/null || { cat "$D/dump"; exit 1; }
}
step 11
cat > "$main" <<'EOF'
registry Step { void advance(); }
module A { int x = 10; pub void bump() { x += 5; } }
module B : Step { void advance() { try A::bump(); } }
void init() {}
void tick() { try Step::advance(0); }
EOF
"$CB" apply "$D" --quick
step 16
sed 's/int x = 10/float x = 10.0/; s/x += 5/x += 5.0/' "$main" > "$D/new"
mv "$D/new" "$main"
echo 'migrate state(old, new) { new.A::x = (float)old.A::x * 2.0; }' > "$D/changeable/migrate.cbang"
"$CB" apply "$D" --quick
step 37
echo 'modules and registries passed'
