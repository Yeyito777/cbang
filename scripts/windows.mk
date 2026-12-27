# make windows builds a native x64 console compiler. WIN_APP is an optional
# source file with cb_app_start for a packaged GUI executable.
.DEFAULT_GOAL := windows-build
WIN_CC ?= x86_64-w64-mingw32-gcc-posix
WIN_RC ?= x86_64-w64-mingw32-windres
WIN_DIR := build/windows
WIN_SDL ?= $(WIN_DIR)/SDL2-2.32.10/x86_64-w64-mingw32
WIN_EXE ?= $(WIN_DIR)/cbang.exe
SRC += src/windows.c src/winfs.c $(WIN_APP)
HDR += src/winfs.h src/winspawn.h src/wincontrol.h scripts/windows.mk
FEATURES := -D_WIN32_WINNT=0x0A00 -DSDL_MAIN_HANDLED -DCB_SDL -I$(WIN_SDL)/include/SDL2 -Isrc
# A game opened inside Explorer's compressed folder may arrive as just
# its EXE. It needs to run far enough to explain how to extract the ZIP.
# SDL's static dependencies are from its MinGW sdl2.pc.
WIN_SDL_LINK := $(WIN_SDL)/lib/libSDL2.dll.a
ifneq ($(WIN_APP),)
WIN_SDL_LINK := $(WIN_SDL)/lib/libSDL2.a -ldinput8 -ldxguid -ldxerr8 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 -lshell32 -lsetupapi -lversion -luuid
endif
LIBS := $(WIN_SDL_LINK) -lwinpthread -lws2_32 -lshell32 -lole32 -luuid -lbcrypt -ldwmapi -ldxgi -ldxguid -luser32 -lcomctl32 -ladvapi32 -lm
# winpthreads takes the default stack reserve from the PE header.
WIN_LINK := -municode -static -Wl,--stack,67108864 -Wl,--no-insert-timestamp
ifneq ($(WIN_APP),)
FEATURES += -DCB_APP
ifneq ($(WIN_APP_NAME),)
FEATURES += '-DCB_APP_NAME="$(WIN_APP_NAME)"'
endif
WIN_LINK += -mwindows
endif
ifeq ($(NATIVE),0)
SRC += src/gpu.c
else
include scripts/windows-gpu.mk
endif

.PHONY: windows-build
windows-build: $(WIN_EXE) $(WIN_DIR)/SDL2.dll

$(WIN_SDL)/bin/SDL2.dll: scripts/windows-sdl.sh
	sh scripts/windows-sdl.sh $(WIN_DIR)

$(WIN_DIR)/SDL2.dll: $(WIN_SDL)/bin/SDL2.dll
	cp $< $@

$(WIN_DIR)/manifest.o: scripts/windows.rc scripts/windows.manifest
	mkdir -p $(WIN_DIR)
	$(WIN_RC) -I scripts -i $< -o $@

$(WIN_EXE): $(SRC) $(HDR) build/rt_h.c $(SHADER_LIB) $(WIN_DIR)/manifest.o $(WIN_RESOURCE) $(WIN_SDL)/bin/SDL2.dll Makefile FORCE
	mkdir -p $(@D)
	$(WIN_CC) $(CFLAGS) $(FEATURES) $(WIN_LINK) -o $@.new $(SRC) build/rt_h.c $(WIN_DIR)/manifest.o $(WIN_RESOURCE) $(LIBS)
	mv $@.new $@
