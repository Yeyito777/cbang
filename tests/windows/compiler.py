"""Check cross and/or native Windows builds, separately or on one source tree.

  python3 tests/windows/compiler.py --cross ./cbang
  python3 tests/windows/compiler.py --native build/windows/cbang.exe
  python3 tests/windows/compiler.py --cross ./cbang --native build/windows/cbang.exe --wine wine64

Use a MinGW-w64 GCC executable on PATH (Wine: WINEPATH) for --native.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


MAIN = """\
void init() {
    byte buf[8];
    int n = try asset_read("map", buf);
    print("result", try answer(), n, buf[0]);
}
void tick() { }
"""
DEEP = """\
struct Big { int pad[4000]; }
depth(100000) int f(Big b, int n) {
    b.pad[0] = n;
    if (n == 0) return b.pad[0];
    return try f(b, n - 1) + b.pad[1];
}
void init() { }
void tick() { Big b; int x = f(b, 3) catch 0; }
"""


def check(root, cross, native):
    app = "C!'s game (遊び)"
    src = root / app / "changeable"
    binary = src.parent / "binary"
    (src / "assets").mkdir(parents=True)
    (src / "math").mkdir()
    main = src / "main.cbang"
    main.write_text(MAIN, encoding="utf-8")
    part = src / "math" / "数.cbang"
    part.write_bytes(b"long answer() { return 5000000001L; }\r\n")
    asset = src / "assets" / "map"
    asset.write_bytes(b"A\r\n\0")
    index = binary / "windows.txt"

    def run(cli, *args, error=None, **env):
        proc = subprocess.run([*cli, *args], cwd=root, timeout=90, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env={**os.environ, "CBANG_JOBS": "2",
                                                            "CBANG_LIGHT": "0", **env})
        out = proc.stdout.decode("utf-8", errors="replace")
        if (proc.returncode != 0) != (error is not None) or (error and error not in out):
            raise RuntimeError(f"{args} returned {proc.returncode}, expected {error or 'success'}\n{out}")
        return out

    def validate(code):
        dll = (binary / (code + ".dll")).read_bytes()
        meta = (binary / (code + ".meta")).read_text()
        assert dll[:2] == b"MZ" and b"cbang_module\0" in dll
        assert "platform=Windows-x86_64\n" in meta and re.search(r"stack=[1-9][0-9]*\n", meta)
        assert not any(binary.glob("*.objs")) and not any(binary.glob("*.u*.*"))

    if cross:
        def package(**env):
            run(cross, "build-windows", app, **env)
            assert re.fullmatch(rb"[0-9a-f]{16} [0-9a-f]{16}\n", index.read_bytes())
            code, assets = index.read_text().split()
            validate(code)
            row = binary / ("assets-" + assets + ".txt")
            digest, size, name = row.read_text().split()
            assert name == "map" and int(size) == asset.stat().st_size
            assert (binary / "assets" / digest).read_bytes() == asset.read_bytes()
            return code, assets

        code, assets = package()
        # The DLL is reusable on an asset-only edit. The new asset id is published with it.
        asset.write_bytes(b"A\r\n\0!")
        again, changed = package(CBANG_WINDOWS_CC="missing-gcc")
        assert again == code and changed != assets
        previous = index.read_bytes()
        for extra, error in [('unsafe void bad() {}', 'unsafe code'),
                             ('include "math.h";', 'C headers')]:
            main.write_text(MAIN + extra, encoding="utf-8")
            run(cross, "build-windows", app, error=error)
            assert index.read_bytes() == previous
        main.write_text(MAIN + "// New code", encoding="utf-8")
        run(cross, "build-windows", app, CBANG_WINDOWS_CC="missing-gcc", error="Windows C compiler failed")
        assert index.read_bytes() == previous
        main.write_text(MAIN, encoding="utf-8")
        bad = src / "assets" / "bad name"
        bad.touch()
        run(cross, "build-windows", app, error="bad name")
        assert index.read_bytes() == previous
        bad.unlink()

    if native:
        if cross:
            # An unchanged Windows checkout must find the cross-built DLL without GCC.
            assert code in run(native, "build", app, CBANG_CC="missing-gcc")
        part.write_bytes(b"long answer() { return 5000000002L; }\r\n")
        run(native, "build", app, CBANG_CC="missing-gcc", error="C compiler")
        versions = set()
        for light in ("0", "1"):
            result = run(native, "build", app, CBANG_LIGHT=light)
            built = re.search(r"version ([0-9a-f]{16})", result)[1]
            validate(built)
            versions.add(built)
            out = run(native, app, "--headless", "--ticks", "1", CBANG_LIGHT=light, CBANG_CC="missing-gcc")
            assert f"result 5000000002 {asset.stat().st_size} 65" in out, out
        assert len(versions) == 2
        # A cold launch starts the compiler in another job under the holder.
        part.write_bytes(b"long answer() { return 5000000003L; }\r\n")
        out = run(native, app, "--headless", "--ticks", "1")
        assert "result 5000000003" in out, out
        # CreateProcessW may refuse a directory longer than MAX_PATH even
        # when the compiler only receives relative file names.
        far = Path(app, "long", *["x" * 200] * 3)
        base = root
        if os.name == "nt":
            # Python itself can be subject to MAX_PATH. Keep the extended
            # prefix confined to fixture setup and cleanup.
            far = root.resolve() / far
            path = str(root.resolve())
            if path.startswith("\\\\"):
                path = "UNC\\" + path[2:]
            base = Path("\\\\?\\" + path)
        start = base / app / "long"
        start.mkdir()
        try:
            long_src = start.joinpath(*["x" * 200] * 3, "changeable")
            long_src.mkdir(parents=True)
            (long_src / "main.cbang").write_text("void init() {} void tick() {}")
            run(native, "build", far, CBANG_JOBS="1")
            run(native, "build", far, CBANG_LIGHT="1")
        finally:
            shutil.rmtree(start)

    # Refuse a new C file even when the same C! source was already built.
    extra_c = src / "math" / "extra.c"
    extra_c.touch()
    for cli, command in [(cross, "build-windows"), (native, "build")]:
        if cli:
            run(cli, command, app, error="C files")
    extra_c.unlink()
    main.write_text(DEEP, encoding="utf-8")
    for cli, command in [(cross, "build-windows"), (native, "build")]:
        if cli:
            run(cli, command, app, error="KB of stack")
    if cross:
        assert index.read_bytes() == previous


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cross", type=Path, help="Linux cbang")
    parser.add_argument("--native", type=Path, help="Windows cbang.exe")
    parser.add_argument("--wine", help="Wine command for --native")
    args = parser.parse_args()
    if not (args.cross or args.native):
        parser.error("supply --native, --cross or both")
    with tempfile.TemporaryDirectory() as tmp:
        prefix = [args.wine] if args.wine else []
        check(Path(tmp), [args.cross.resolve()] if args.cross else [],
              prefix + [args.native.resolve()] if args.native else [])
    print("Windows compiler checks passed")
