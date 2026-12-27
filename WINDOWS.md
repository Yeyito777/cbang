# C! on Windows x64

A packaged game includes its compiled code. Players extract the complete
directory and open the EXE. They need no compiler, SDK or administrator
rights. Games using WGSL need [Vulkan 1.3](GPU.md). Install a current
graphics driver for the GPU. A game using only the pixel buffer can run
without Vulkan. The target is 64-bit Windows 10 and 11 on x86-64.

## Build on Linux

Use GNU make, a host C compiler and MinGW-w64 GCC with POSIX threads.
On Ubuntu install `build-essential pkg-config gcc-mingw-w64-x86-64-posix
binutils-mingw-w64-x86-64 curl ca-certificates libvulkan-dev`, plus Rust
1.87 or newer and Cargo from rustup. GPU builds use its bundled LLD
for correct thread-local storage when Windows relocates the executable.
To use a system LLD, set `WIN_LLD` to the absolute path of `ld.lld`.
From the C! root run

```sh
rustup target add x86_64-pc-windows-gnu
make
make windows
```

`./cbang` is the host compiler. `build/windows/cbang.exe` and
`build/windows/SDL2.dll` are the Windows compiler and runtime. Copy both
to the same folder. The build downloads the official SDL2 2.32.10 MinGW
archive, checks its digest and builds the WGSL translator from the locked
Cargo dependencies. `make windows NATIVE=0` omits Vulkan and Rust.

Override `WIN_CC` and `WIN_RC` for the executable build or `CBANG_WINDOWS_CC`
for the Linux compiler's DLL build. Both C compilers default to
`x86_64-w64-mingw32-gcc-posix`. Specify the executable alone. Using a
different compiler with an existing project requires a clean build directory
to replace cached DLLs.

## Edit a program on Windows

Put a native x64 MinGW-w64 GCC on PATH. With MSYS2, install
`mingw-w64-ucrt-x86_64-gcc` and put its `ucrt64\bin` directory on PATH in
the shell starting the compiler. Alternatively set `CBANG_CC` to the
absolute path of `gcc.exe`. Run from PowerShell, for example

```powershell
$env:Path = "C:\msys64\ucrt64\bin;" + $env:Path
.\cbang.exe .\examples\dodge
```

In a second shell, edit a file under `examples\dodge\changeable` and run

```powershell
.\cbang.exe apply .\examples\dodge
.\cbang.exe status .\examples\dodge
.\cbang.exe dump .\examples\dodge score best
```

The normal developer layout uses `data` and `binary` inside the project.
The holder loads a new DLL for each changed build. Control commands use
local named pipes for the current Windows user. `--many` and `DIR@N` address
multiple copies. As on Linux, a failed live change leaves the old code
in place. The Windows compiler reuses complete DLLs, including cross-built
ones with the same version, and skips the Unix shared object cache.

## Package a game

Use the same C! checkout for the DLL and the launcher. This example packages
one demo in a fresh directory. It needs no C compiler on the Windows PC.

```sh
make windows WIN_APP=tests/windows/app.c WIN_EXE=build/windows/Dodge.exe
dir=$(mktemp -d)
mkdir "$dir/Dodge"
cp -R examples/dodge/changeable "$dir/"
./cbang build-windows "$dir"
cp build/windows/Dodge.exe "$dir/Dodge/"
mkdir "$dir/Dodge/binary"
cd "$dir/binary"
read -r code assets < windows.txt
cp windows.txt "$code.dll" "$code.meta" "assets-$assets.txt" ../Dodge/binary/
if test -d assets; then cp -R assets ../Dodge/binary/; fi
```

Distribute the `Dodge` directory together with the relevant third-party
notices, including SDL2 and [Windows math](WINDOWS-MATH-LICENSE.txt).
For a reused build tree, include only files from `binary/assets/` named
in the referenced manifest. Keep source, other versions, generated C,
test results and saves out of the archive.

`WIN_APP` is a C file defining `cb_app_start`. The [example](tests/windows/app.c)
makes the directory of the EXE its first argument. A game can also set
window dimensions and tick rate there. Call `cb_require_vulkan()` there if
a graphical launch needs Vulkan. This keeps CPU-only applications and headless
tools usable without a graphics driver. `WIN_RESOURCE` can name an object
built with windres for the app icon. The GUI executable links SDL2 statically and looks up the
packaged DLL and asset snapshot in `binary/windows.txt` beside the EXE,
independent of the working directory. Each ID is sixteen lowercase hex
digits. Build-windows writes the index last. These are version identifiers.
Only run packages from a trusted source.

Set `WIN_APP_NAME=Dodge` when building a launcher to keep one save folder
even if the EXE is moved or renamed. Without this setting the name comes
from the EXE. For `Dodge`, saves go in `%LOCALAPPDATA%\Dodge\data` and an Explorer
launch writes diagnostics to `%LOCALAPPDATA%\Dodge\last.log`. Use a simple
ASCII name of letters, digits, underscores and hyphens and keep it stable
across versions. Paths to the folder may contain spaces and Unicode.
A save replaces the old file whole. If a virus scanner has it open, the
write waits up to a second, then reports an Error and leaves the old file.
Signing out or shutting Windows down gives the program its last tick
(`closing()`) and finishes its writes, as closing the window does.
Launching it twice brings back the first window. Alt+Enter toggles borderless
fullscreen in packaged apps. `Dodge.exe --cbang` accepts control commands
like the console compiler.

## Scope and tests

- Windows supports native C! code, asset swaps, input, clipboard, SDL audio,
  microphone, UDP, TCP, screenshots and MP4 capture. Opus is optional via
  `libopus-0.dll` beside the EXE. Media Foundation is loaded when recording.
- C files and C headers, C exports, `--main`, Unix descriptor waits, PTYs,
  terminal mode, local Unix sockets, spare holders, holder upgrades,
  built-in H.264/AAC decoding and CUDA are unavailable. Cross-packaging
  rejects unsafe code. Native development still permits explicitly allowed
  unsafe code.
- See [the MSYS2 suite](tests/windows/suite.md) for coverage and how to run
  it. On Linux, run `CBANG=$PWD/cbang sh tests/windows/emit.sh` and
  `python3 tests/windows/compiler.py --cross ./cbang`. On Windows run
  `python tests/windows/compiler.py --native build/windows/cbang.exe` and
  `python tests/windows/holder.py build/windows/cbang.exe`. See
  [GPU.md](GPU.md#check-vulkan-on-windows-and-linux) for a pixel comparison.
  The files, floor, session, devices and movie probes in `tests/windows` contain
  standalone build instructions.
