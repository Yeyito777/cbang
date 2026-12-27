# Cross-build the same Vulkan driver and WGSL translator as on Linux.
# Use just the platform-independent headers from libvulkan-dev. Adding
# /usr/include to MinGW's search path would also pick up the host libc.
VULKAN_INCLUDE ?= /usr/include
VK_HEADERS = build/windows/vk-include
FEATURES += -DCB_NATIVE_GPU -I$(VK_HEADERS)
SRC += src/gpu_vulkan.c src/pipe_win.c
HDR += src/gpu_shader.h src/stage_cache.h src/gpu_draw.h src/gpu_present_vk.h src/gpu_win32.h src/prewarm.h src/gpu_prepare_vk.h scripts/windows-gpu.mk $(VK_HEADERS)/.ready src/movie_win.h src/movie_vk.h src/movie_common.h
SHADER_LIB = build/translator/x86_64-pc-windows-gnu/release/libcbshader.a
LIBS := $(SHADER_LIB) -lcrypt32 -lmfuuid -lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization $(LIBS)

$(VK_HEADERS)/.ready: $(VULKAN_INCLUDE)/vulkan/vulkan_core.h scripts/windows-gpu.mk
	mkdir -p $(VK_HEADERS)
	cp -R "$(VULKAN_INCLUDE)/vulkan" "$(VULKAN_INCLUDE)/vk_video" $(VK_HEADERS)/
	touch $@

ifneq ($(WIN_APP),)
# LLD hashes local DWARF paths into a CodeView ID that survives stripping.
WIN_LINK += -Wl,--build-id=none
# Let Cargo notice a packager's path remapping after a regular CLI build.
$(SHADER_LIB): FORCE
endif

$(SHADER_LIB): native-shader/Cargo.toml native-shader/Cargo.lock $(wildcard native-shader/src/*.rs) scripts/native-cargo.sh
	sh scripts/native-cargo.sh build --release --target x86_64-pc-windows-gnu

# Old MinGW linkers (including Ubuntu 24.04's) emit HIGHLOW base
# relocations for SECREL offsets into Rust TLS. Windows rebases the
# executable and the first validation on a worker reads the wrong address.
# Use Rust's MinGW-capable LLD. On Debian the cross collect2 can select
# a hardcoded ld even with -fuse-ld=lld, so supply the linker directly.
WIN_LLD ?= $(shell "$${RUSTC:-rustc}" --print target-libdir)/../bin/gcc-ld/ld.lld
HDR += $(WIN_DIR)/lld/collect2
WIN_LINK += -B$(WIN_DIR)/lld/ -fno-use-linker-plugin

$(WIN_DIR)/lld/collect2: FORCE
	@test -x "$(WIN_LLD)" || { echo 'Install Rust with rustup or set WIN_LLD to an absolute ld.lld path.' >&2; exit 1; }
	mkdir -p $(@D)
	ln -sf "$(WIN_LLD)" $@
