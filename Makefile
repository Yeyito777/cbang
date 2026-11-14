CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-format-nonliteral -Wno-missing-field-initializers -std=gnu11

# Optional parts are found at build time. FEATURES is kept apart from CFLAGS so
# that overriding CFLAGS (as test-sanitize does) keeps them.
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
FEATURES =
LIBS = -lm -ldl -lpthread
ifeq ($(UNAME_S),Darwin)
LIBS += -framework Foundation -framework CoreVideo
endif

SDL_LIBS := $(shell sdl2-config --libs 2>/dev/null)
ifneq ($(SDL_LIBS),)
FEATURES += -DCB_SDL $(shell sdl2-config --cflags 2>/dev/null)
LIBS += $(SDL_LIBS)
endif

# GPU: wgpu-native, fetched by `make deps` into deps/wgpu/<platform>
ifeq ($(UNAME_S),Darwin)
WGPU_DIR = deps/wgpu/macos-$(subst arm64,aarch64,$(UNAME_M))
else
WGPU_DIR = deps/wgpu/linux-$(UNAME_M)
endif
ifneq ($(wildcard $(WGPU_DIR)/lib/libwgpu_native.a),)
FEATURES += -DCB_GPU -I$(WGPU_DIR)/include
LIBS += $(WGPU_DIR)/lib/libwgpu_native.a
ifeq ($(UNAME_S),Darwin)
LIBS += -framework Metal -framework QuartzCore -framework CoreFoundation -framework CoreGraphics -framework IOKit
endif
endif

SRC = src/main.c src/util.c src/lex.c src/parse.c src/check.c src/emit.c src/compile.c src/holder.c src/floor.c src/assets.c src/gpu.c src/effects.c src/keys.c
HDR = src/cbang.h src/rt.h src/floor.h

cbang: $(SRC) $(HDR) build/rt_h.c
	$(CC) $(CFLAGS) $(FEATURES) -o $@ $(SRC) build/rt_h.c $(LIBS)

deps:
	sh scripts/fetch-wgpu.sh

# rt.h is embedded so the generated C can include it wherever cbang is installed
build/rt_h.c: src/rt.h
	mkdir -p build
	(echo 'const unsigned char cb_rt_h[] = {'; \
	 od -An -v -tx1 src/rt.h | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; \
	 echo 'const unsigned int cb_rt_h_len = sizeof cb_rt_h;') > $@

test: cbang
	sh tests/run.sh

# The whole suite with the holder and the generated C under ASan and UBSan.
# report_globals=0: ASan otherwise misreports a library that is loaded where an
# unloaded one used to be.
SAN = -fsanitize=address,undefined -fno-sanitize-recover=undefined
test-sanitize:
	$(MAKE) clean
	$(MAKE) cbang CFLAGS="-O1 -g $(SAN) -fno-omit-frame-pointer -std=gnu11"
	CBANG_CC="$(CC) $(SAN) -g" ASAN_OPTIONS=detect_leaks=0:report_globals=0 sh tests/run.sh
	$(MAKE) clean

clean:
	rm -rf cbang build cbang.dSYM

.PHONY: test test-sanitize clean deps
