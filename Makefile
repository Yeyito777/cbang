CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-format-nonliteral -Wno-missing-field-initializers -std=gnu11

# Optional parts are found at build time. FEATURES is kept apart from CFLAGS so
# that overriding CFLAGS (as test-sanitize does) keeps them.
ifneq ($(WINDOWS),1)
UNAME_S := $(shell uname -s)
FEATURES =
LIBS = -lm -ldl -lpthread
ifeq ($(UNAME_S),Darwin)
FEATURES += -DCB_SHA_COMMONCRYPTO
LIBS += -framework Foundation -framework CoreFoundation -framework AudioToolbox -framework CoreAudio -framework VideoToolbox -framework CoreMedia -framework CoreVideo
endif

SDL_LIBS := $(shell sdl2-config --libs 2>/dev/null)
ifneq ($(SDL_LIBS),)
FEATURES += -DCB_SDL $(shell sdl2-config --cflags 2>/dev/null)
LIBS += $(SDL_LIBS)
ifeq ($(UNAME_S),Darwin)
LIBS += -framework CoreVideo -framework Carbon
else
# the clipboard and window properties of X11; a system without its headers does without
ifneq ($(shell pkg-config --exists x11 2>/dev/null && echo yes),)
FEATURES += -DCB_X11 $(shell pkg-config --cflags x11)
LIBS += $(shell pkg-config --libs x11)
endif
endif
endif
ifeq ($(UNAME_S),Linux)
FEATURES += -D_GNU_SOURCE
ifneq ($(shell pkg-config --atleast-version=3.0 libcrypto 2>/dev/null && echo yes),)
FEATURES += -DCB_SHA_OPENSSL $(shell pkg-config --cflags libcrypto)
endif
LIBS += -lutil
# Sound that knows when it is heard. Only the headers here too: the library is loaded with the first sound.
ifneq ($(shell pkg-config --exists libpulse 2>/dev/null && echo yes),)
FEATURES += -DCB_PULSE $(shell pkg-config --cflags libpulse)
endif
# Video and AAC. Only the headers are used here: a running program loads the library when it first decodes something.
ifneq ($(shell pkg-config --atleast-version=59.24 libavcodec 2>/dev/null && echo yes),)
FEATURES += -DCB_AVCODEC $(shell pkg-config --cflags libavcodec libavutil)
endif
endif

endif

SRC = src/main.c src/util.c src/lex.c src/parse.c src/modules.c src/check.c src/layout.c src/emit.c src/cfront.c src/cfemit.c src/clayout.c src/cfiles.c src/cinc.c src/cccache.c src/compile.c src/holder.c src/floor.c src/assets.c src/gpu_cuda.c src/net.c src/effects.c src/facts.c src/prove.c src/keys.c src/pty.c src/term.c src/desk.c src/decode.c src/opus.c src/sound.c src/speaker.c src/mic.c
ifeq ($(WINDOWS),1)
include scripts/windows.mk
else
ifeq ($(UNAME_S),Darwin)
SRC += src/paste_mac.m src/menu_mac.m
LIBS += -framework AppKit -framework ImageIO -framework CoreGraphics
endif
HDR = src/cccache.h src/cinc.h src/cfront.h src/clayout.h src/cfiles.h src/native.h src/queue.h src/pacing.h src/speaker.h src/spare.h src/paste_mac.h src/menu_mac.h src/prewarm.h src/upgrade.h src/islands.h src/dump.h src/generic.inc src/cbang.h src/rt.h src/floor.h src/gpu_cuda.h src/gpu_host.h

# The direct graphics drivers share Naga for validated WGSL translation.
# CUDA compute uses the dynamically loaded driver API and needs no SDK.
NATIVE ?= auto
METAL_STAGE_CACHE ?= 0
ENABLED := $(NATIVE)
ifeq ($(NATIVE),auto)
ifeq ($(UNAME_S),Darwin)
ENABLED := $(shell sh scripts/native-cargo.sh probe)
else ifeq ($(UNAME_S),Linux)
ENABLED := $(shell pkg-config --atleast-version=1.3 vulkan 2>/dev/null && sh scripts/native-cargo.sh probe)
endif
endif
ifneq ($(filter 1 yes,$(ENABLED)),)
FEATURES += -DCB_NATIVE_GPU
HDR += src/gpu_shader.h src/gpu_draw.h src/movie_common.h
ifeq ($(UNAME_S),Darwin)
STAGE_CACHE := $(METAL_STAGE_CACHE)
else
STAGE_CACHE := 1
endif
ifeq ($(STAGE_CACHE),1)
HDR += src/stage_cache.h scripts/stage-id.sh
SRC += src/stage_cache.c
STAGE_ID = -DCB_STAGE_BUILD='"$(shell sh scripts/stage-id.sh $(SHADER_LIB) src/gpu_shader.h src/stage_cache.[ch] src/cbang.h src/gpu_vulkan.c src/gpu_metal.m)"'
endif
SHADER_LIB = build/translator/release/libcbshader.a
LIBS := $(SHADER_LIB) $(LIBS)
ifeq ($(UNAME_S),Darwin)
SRC += src/gpu_metal.m
HDR += src/movie.h
LIBS += -framework AVFoundation -framework CoreMedia -framework CoreVideo
FEATURES += -fblocks
ifeq ($(METAL_STAGE_CACHE),1)
FEATURES += -DCB_METAL_STAGE_CACHE
endif
LIBS += -framework Metal -framework QuartzCore -framework CoreGraphics
else
SRC += src/gpu_vulkan.c
HDR += src/gpu_prepare_vk.h src/gpu_present_vk.h src/movie_vk.h
FEATURES += $(shell pkg-config --cflags vulkan)
LIBS += -lvulkan
endif
else
SRC += src/gpu.c
endif

# BIN can be pointed elsewhere to build a second copy beside the one in use.
# The new binary is moved into place whole: a game may be running from the old
# one, and writing over a running program's file can kill it.
BIN ?= cbang
$(BIN): $(SRC) $(HDR) build/rt_h.c $(SHADER_LIB) Makefile build/gpu-config
	$(CC) $(CFLAGS) $(FEATURES) $(STAGE_ID) -o $@.new $(SRC) build/rt_h.c $(LIBS)
	mv $@.new $@

# Re-link when a driver is enabled or disabled.
build/gpu-config: FORCE
	mkdir -p build
	@printf '%s\n' '$(FEATURES)' '$(LIBS)' > $@.$$$$; \
	  if cmp -s $@.$$$$ $@; then rm $@.$$$$; else mv $@.$$$$ $@; fi

build/translator/release/libcbshader.a: native-shader/Cargo.toml native-shader/Cargo.lock $(wildcard native-shader/src/*.rs) scripts/native-cargo.sh
	sh scripts/native-cargo.sh build --release

endif

FORCE:

.PHONY: windows
windows:
	$(MAKE) WINDOWS=1 windows-build

# rt.h is embedded so the generated C can include it wherever cbang is installed
build/rt_h.c: src/rt.h src/rt_win.h lib/scheduler.cbang
	mkdir -p build
	(echo 'const unsigned char cb_rt_h[] = {'; \
	 od -An -v -tx1 src/rt.h | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; \
	 echo 'const unsigned int cb_rt_h_len = sizeof cb_rt_h;'; \
	 echo 'const unsigned char cb_rt_win_h[] = {'; \
	 od -An -v -tx1 src/rt_win.h | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '0};'; \
	 echo 'const unsigned char cb_scheduler[] = {'; \
	 od -An -v -tx1 lib/scheduler.cbang | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '0};') > $@

test: $(BIN)
ifneq ($(SHADER_LIB),)
	sh scripts/native-cargo.sh test --release
endif
	CBANG=$(CURDIR)/$(BIN) sh tests/run.sh

# The whole suite with the holder and the generated C under ASan and UBSan.
# report_globals=0: ASan otherwise misreports a library that is loaded where an
# unloaded one used to be.
# It builds its own copy, build/cbang-san, and leaves ./cbang alone.
SAN = -fsanitize=address,undefined -fno-sanitize-recover=undefined
# With Clang's ASan the fallback stack slots for escaping locals are
# dynamic by default. Give them fixed places so -fstack-usage counts
# them at every recursive call, even with use-after-return checks on.
SAN_CLANG = $(shell $(CC) -dM -E -x c /dev/null | grep -q ' __clang__ ' && echo yes)
SAN_STACK = $(if $(SAN_CLANG),-mllvm -asan-stack-dynamic-alloca=0)
ifeq ($(UNAME_S),Linux)
# Libraries with C files require a definition for every symbol at link
# time. Link them and the holder to the same shared ASan runtime.
SAN += $(if $(SAN_CLANG),-shared-libasan)
SAN_ENV = $(if $(SAN_CLANG),LD_LIBRARY_PATH="$(shell $(CC) --print-runtime-dir)$${LD_LIBRARY_PATH:+:$$LD_LIBRARY_PATH}")
endif
test-sanitize: build/rt_h.c
	rm -f build/cbang-san
	$(MAKE) BIN=build/cbang-san CFLAGS="-O1 -g $(SAN) -fno-omit-frame-pointer -std=gnu11"
	$(SAN_ENV) CBANG=$(CURDIR)/build/cbang-san CBANG_CC="$(CC) $(SAN) $(SAN_STACK) -g" ASAN_OPTIONS=detect_leaks=0:report_globals=0 sh tests/run.sh
	rm -rf build/cbang-san build/cbang-san.dSYM

clean:
	rm -rf cbang build cbang.dSYM

.PHONY: FORCE test test-sanitize clean
