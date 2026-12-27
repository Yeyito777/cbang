"""Exercise the Windows compiler and holder, including a refused live change.

    python tests/windows/holder.py build/cbang.exe
    python3 tests/windows/holder.py build/cbang.exe --wine /usr/lib/wine/wine64

Run with a native MinGW compiler on the Windows PATH (WINEPATH under Wine).
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time


def check(output, *pieces):
    for piece in pieces:
        if piece not in output:
            raise AssertionError(f"{piece!r} missing from {output!r}")


def exercise(cli, root):
    game = "jeu d’été 世界 🚀"
    change = root / game / "changeable"
    source = change / "main.cbang"
    migration = change / "migrate.cbang"
    asset = change / "assets" / "test.txt"
    asset.parent.mkdir(parents=True)
    asset.write_bytes(b"old")
    code = """
int score;
int first;
int size;
int grid[512];
void init() { score = 42; }
void tick() {
    parallel for (int i = 0; i < 512; i++) { try grid[i] = i; }
    score += grid[1];
    size = try asset_size("test.txt");
    if (copy_running(1)) { first = copy_number(); }
    tick_wait(-1);
}
"""
    # Both the schema sent to apply and a full dump exceed one pipe buffer.
    code += "".join(f"int additional_global_number_{i} = {i};\n" for i in range(500))
    source.write_text(code, encoding="utf-8")
    holders = {}
    env = dict(os.environ, CBANG_NO_BACKGROUND_BUILD="1", CBANG_THREADS="2", CBANG_JOBS="2")

    def command(*args, success=True):
        result = subprocess.run(cli + list(args), cwd=root, env=env, timeout=90,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = result.stdout.decode("utf-8", errors="replace")
        if (result.returncode == 0) != success:
            raise AssertionError(f"{args} returned {result.returncode}: {text}")
        return text

    def start(name, *options):
        log = root / f"run-{len(holders)}.log"
        with log.open("wb") as out:
            proc = subprocess.Popen(cli + [game, "--headless", *options], cwd=root, env=env,
                                    stdout=out, stderr=subprocess.STDOUT)
        holders[name] = proc
        deadline = time.monotonic() + 90
        while proc.poll() is None and time.monotonic() < deadline:
            if b"cbang: running " in log.read_bytes():
                check(command("status", name), "running code=")
                return
            try:
                proc.wait(timeout=.05)
            except subprocess.TimeoutExpired:
                pass
        raise AssertionError(log.read_text(encoding="utf-8", errors="replace"))

    def stop(name):
        check(command("quit", name), "ok")
        if holders[name].wait(timeout=10) != 0:
            raise AssertionError(f"{name} failed to stop cleanly")
        del holders[name]

    try:
        start(game, "--paused")
        check(command(game, "--headless", "--paused", success=False), "already running")
        start(game + "@2", "--paused", "--many")
        check(command("status", game), "@1:", "@2:")
        check(command("step", game + "@2", "7"), "ok")
        check(command("dump", game + "@2", "score", "first"), "score = 49", "first = 2")
        check(command("dump", game + "/.@1"), "score = 42")
        stop(game + "@2")

        command("step", game, "3")
        check(command("dump", game), "score = 45", "size = 3", "additional_global_number_499 = 499")
        check(command("perf", game), "parallel:")
        source.write_text("int bonus = 99;\n" + code.replace("grid[1]", "grid[2]"), encoding="utf-8")
        migration.write_text("migrate state(old, new) { fail BadHandle; }\n", encoding="utf-8")
        asset.write_bytes(b"new asset")
        check(command("apply", game, "--quick", success=False), "nothing was changed")
        command("step", game, "1")
        check(command("dump", game), "score = 46", "size = 3")
        migration.unlink()
        check(command("apply", game, "--quick"), "memory migrated")
        command("step", game, "2")
        check(command("dump", game), "score = 50", "bonus = 99", "size = 9")
        check(command("errors", game), "no uncaught Errors")
        stop(game)

        # A sleeper must serve commands, and wake for the new code.
        start(game)
        check(command("dump", game), "score = 44")
        source.write_text(source.read_text(encoding="utf-8").replace("grid[2]", "grid[3]"),
                          encoding="utf-8")
        check(command("apply", game, "--quick"), "memory untouched")
        check(command("dump", game), "score = 47")
        stop(game)
    finally:
        for proc in holders.values():
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cbang", type=Path)
    parser.add_argument("--wine", metavar="PATH")
    args = parser.parse_args()
    command_line = ([args.wine] if args.wine else []) + [str(args.cbang.resolve())]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as temporary:
        exercise(command_line, Path(temporary))
    print("Windows holder passed")
