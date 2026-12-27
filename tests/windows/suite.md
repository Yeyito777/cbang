# C! tests on Windows

Use an LF checkout. From MSYS2 Bash at the repo root, with the x64 UCRT64
GCC toolchain, Bash, coreutils, diffutils, findutils, grep, sed and awk
installed, run the console compiler with SDL2.dll next to it.

```sh
export PATH="/ucrt64/bin:/usr/bin:$PATH"
export CBANG_EXE="$PWD/build/windows/cbang.exe" CBANG_JOBS=2 TMPDIR=/tmp
bash tests/windows/run.sh
```

For Wine on Linux, set `CBANG_EXE` the same way. Also set `WINE` to
`wine64` (or its absolute path), `WINEPREFIX` to a dedicated Wine prefix
and `WINEPATH` to the **Windows** path of the native MinGW-w64 GCC bin
directory, for example `Z:\opt\ucrt64\bin`. The compiler launches Windows gcc.exe,
even on Linux. Wine must map its Z: drive to the Linux root directory.

The command runs the core of tests/run.sh, then its feature and light-build
scripts. Pass names to rerun only particular checks, for example
`bash tests/windows/run.sh core devices light-modules`. Failures in one
script do not stop the others. The original scripts stay unchanged. The
runner adapts temporary copies, translates paths and CRLF output, and
checks DLLs in place of shared objects. For the separate Linux cross-build
and DLL interface test, run `sh tests/windows/emit.sh` with a Linux CBANG.

## Coverage

* Windows locks run against two copies sharing one directory. Unsupported
  local sockets must report NotFound. TCP loopback exercises wake timing.
  The process ID must be positive. There are no Unix socket directory modes,
  cleanup checks or POSIX process probes.
* Devices retain headless input, properties, clipboard, arguments, .start,
  timers, audio, multiple copies, files and program-initiated shutdown.
  Use an absolute path in .start since Wine filters HOME. Disk reads check
  that the actual Windows profile directory is rejected as a file. The
  Unix FIFO case uses a directory.
* Omitted on Windows are C files and headers, the POSIX bare build, shared
  object and shader caches, Unix compiler wrappers and process limits,
  terminal/pty sessions, Unix signals, spare copies, upgrades, PipeWire and
  X11, Linux CUDA mocks and the LD_PRELOAD Vulkan stall and preparation fixtures. The suite still checks compiler build choices and
  splitting from generated files, concurrent projects, unsafe code with
  the Windows CRT, the unavailable CUDA result, headless microphone
  permissions, live edits and a project path over 600 characters long.
* The existing graphics, decoder and Opus probes report when no backend is
  available. Check those lines as well as the summary. Hardware-dependent
  cases require a machine and build with those devices.
