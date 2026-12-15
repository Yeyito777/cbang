CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-format-nonliteral -Wno-missing-field-initializers -std=gnu11

# Optional parts are found at build time. FEATURES is kept apart from CFLAGS so
# that overriding CFLAGS (as test-sanitize does) keeps them.
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
FEATURES =
LIBS = -lm -ldl -lpthread
ifeq ($(UNAME_S),Darwin)
LIBS += -framework Foundation -framework CoreVideo -framework AudioToolbox
endif

SDL_LIBS := $(shell sdl2-config --libs 2>/dev/null)
ifneq ($(SDL_LIBS),)
FEATURES += -DCB_SDL $(shell sdl2-config --cflags 2>/dev/null)
LIBS += $(SDL_LIBS)
endif

# Optional WebGPU compatibility driver: wgpu-native, fetched by `make deps` into deps/wgpu/<platform>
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

SRC = src/main.c src/util.c src/lex.c src/parse.c src/modules.c src/check.c src/emit.c src/compile.c src/holder.c src/floor.c src/assets.c src/gpu.c src/gpu_cuda.c src/net.c src/effects.c src/keys.c
HDR = src/upgrade.h src/islands.h src/generic.inc src/cbang.h src/rt.h src/floor.h src/gpu_cuda.h src/gpu_dispatch.h

# The direct graphics drivers share Naga for validated WGSL translation.
# CUDA compute uses the dynamically loaded driver API and needs no SDK.
NATIVE ?= auto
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
HDR += src/gpu_native.h src/gpu_shader.h
SHADER_LIB = build/native-shader.o
LIBS := $(SHADER_LIB) $(LIBS)
ifeq ($(UNAME_S),Darwin)
SRC += src/gpu_metal.m
FEATURES += -fblocks
LIBS += -framework Metal -framework QuartzCore -framework CoreFoundation -framework CoreGraphics -framework Security
else
SRC += src/gpu_vulkan.c
HDR += src/gpu_present_vk.h
FEATURES += $(shell pkg-config --cflags vulkan)
LIBS += -lvulkan
endif
endif

# BIN can be pointed elsewhere to build a second copy beside the one in use.
# The new binary is moved into place whole: a game may be running from the old
# one, and writing over a running program's file can kill it.
BIN ?= cbang
$(BIN): $(SRC) $(HDR) build/rt_h.c $(SHADER_LIB) Makefile build/gpu-config
	$(CC) $(CFLAGS) $(FEATURES) -o $@.new $(SRC) build/rt_h.c $(LIBS)
	mv $@.new $@

# Re-link when a driver is enabled or disabled, including after make deps.
build/gpu-config: FORCE
	mkdir -p build
	@printf '%s\n' '$(FEATURES)' '$(LIBS)' > $@.$$$$; \
	  if cmp -s $@.$$$$ $@; then rm $@.$$$$; else mv $@.$$$$ $@; fi

FORCE:

# Both static libraries include their own Rust runtime. Keep each runtime
# private, exporting only the translator entry points to the C linker.
build/native-shader.o: build/translator/release/libcbshader.a Makefile
ifeq ($(UNAME_S),Darwin)
	xcrun ld -r -arch $(UNAME_M) -platform_version macos 13.0 $$(xcrun --sdk macosx --show-sdk-version) \
	    -u _cb_shader_validate -u _cb_shader_translate -u _cb_shader_free -u _cb_shader_ptx \
	    -exported_symbol _cb_shader_validate -exported_symbol _cb_shader_translate -exported_symbol _cb_shader_free -exported_symbol _cb_shader_ptx \
	    -o $@.new $<
else
	$(LD) -r --force-group-allocation -u cb_shader_validate -u cb_shader_translate -u cb_shader_free -u cb_shader_ptx -o $@.new $<
	objcopy -G cb_shader_validate -G cb_shader_translate -G cb_shader_free -G cb_shader_ptx $@.new
endif
	mv $@.new $@

build/translator/release/libcbshader.a: native-shader/Cargo.toml native-shader/Cargo.lock $(wildcard native-shader/src/*.rs) scripts/native-cargo.sh
	sh scripts/native-cargo.sh build --release

deps:
	sh scripts/fetch-wgpu.sh

# rt.h is embedded so the generated C can include it wherever cbang is installed
build/rt_h.c: src/rt.h lib/scheduler.cbang
	mkdir -p build
	(echo 'const unsigned char cb_rt_h[] = {'; \
	 od -An -v -tx1 src/rt.h | sed 's/ *\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; \
	 echo 'const unsigned int cb_rt_h_len = sizeof cb_rt_h;'; \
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
test-sanitize: build/rt_h.c
	rm -f build/cbang-san
	$(MAKE) BIN=build/cbang-san CFLAGS="-O1 -g $(SAN) -fno-omit-frame-pointer -std=gnu11"
	CBANG=$(CURDIR)/build/cbang-san CBANG_CC="$(CC) $(SAN) -g" ASAN_OPTIONS=detect_leaks=0:report_globals=0 sh tests/run.sh
	rm -rf build/cbang-san build/cbang-san.dSYM

clean:
	rm -rf cbang build cbang.dSYM

.PHONY: FORCE test test-sanitize clean deps
