"""Check a native or packaged Vulkan holder against the same two pictures.

See GPU.md. The default run needs a window. Use --direct on a device with
a separate presentation queue to make falling back to SDL a test failure.
"""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time


def check(game, opts):
    prefix = [opts.wine] if opts.wine else []
    cbang = [*prefix, str(opts.cbang.resolve())]
    if opts.bundle:
        for name in ("fixture.exe", "SDL2.dll"):
            shutil.copy2(opts.bundle / name, game)
        shutil.copytree(opts.bundle / "binary", game / "binary")
        start = [*prefix, str(game / "fixture.exe")]
    else:
        source = Path(__file__).parent / "gpu" / "changeable"
        shutil.copytree(source, game / "changeable")
        start = [*cbang, "."]
    start += ["--paused", "--size", "320x180", "--scale", "2"]
    if opts.headless:
        start.append("--headless")

    def command(name, *args):
        result = subprocess.run([*cbang, name, ".", *args], cwd=game,
                                stdout=subprocess.PIPE, text=True, timeout=30, check=True)
        return result.stdout

    def shown():
        stats = command("gpu")
        match = re.search(r"shown straight from the GPU: (\d+) frames", stats)
        if not match:
            raise RuntimeError("no direct presenter\n" + stats)
        return int(match.group(1))

    def picture(steps, width, height, rgb):
        before = shown() if opts.direct else 0
        command("step", str(steps))
        errors = command("errors")
        if "no uncaught Errors" not in errors:
            raise RuntimeError(errors + command("gpu") + command("dump", "message"))
        path = game / f"{width}.ppm"
        command("shot", path.name)
        frame = path.read_bytes()
        if frame != f"P6\n{width} {height}\n255\n".encode() + rgb:
            raise RuntimeError(f"wrong {width}x{height} canvas\n" + command("gpu"))
        print(f"{width}x{height} {hashlib.sha256(frame).hexdigest()}")
        if opts.direct:
            deadline = time.monotonic() + 5
            while shown() <= before:
                if time.monotonic() > deadline:
                    raise RuntimeError("no new presentation")
                time.sleep(0.02)

    process = subprocess.Popen(start, cwd=game)
    try:
        deadline = time.monotonic() + 45
        while subprocess.run([*cbang, "status", "."], cwd=game, timeout=15,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            if process.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError("holder failed to start")
            time.sleep(0.05)
        picture(1, 320, 180, bytes([17, 51, 85]) * (320 * 180))
        pixels = b"".join(b"".join(bytes([r, g, 128]) * 320 for r in (32, 224)) * 180
                          for g in (64, 192))
        picture(240, 640, 360, pixels)
        stats = command("gpu")
        print(stats, end="")
        print(command("dump", "vendor", "frames", "timed", "totalUs", "peakUs"), end="")
        if "graphics backend: vulkan" not in stats or "display errors" in stats:
            raise RuntimeError("unexpected GPU status")
    finally:
        if process.poll() is None:
            try:
                command("quit")
                process.wait(timeout=10)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
    if process.returncode:
        raise RuntimeError(f"holder exited with status {process.returncode}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cbang", type=Path, help="control executable")
    parser.add_argument("--bundle", type=Path, help="prepared Windows fixture directory")
    parser.add_argument("--wine", help="Wine executable on a Linux host")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--direct", action="store_true")
    mode.add_argument("--headless", action="store_true")
    with tempfile.TemporaryDirectory(prefix="Vulkan test ") as work:
        check(Path(work), parser.parse_args())
