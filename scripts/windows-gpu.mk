# Cross-build the same Vulkan driver and WGSL translator as on Linux.
# Use just the platform-independent headers from libvulkan-dev. Adding
# /usr/include to MinGW's search path would also pick up the host libc.
VULKAN_INCLUDE ?= /usr/include
VK_HEADERS = build/windows/vk-include
FEATURES += -DCB_NATIVE_GPU -I$(VK_HEADERS)
SRC += src/gpu_vulkan.c
HDR += src/gpu_shader.h src/gpu_draw.h src/gpu_present_vk.h src/gpu_win32.h scripts/windows-gpu.mk $(VK_HEADERS)/.ready src/movie_win.h src/movie_vk.h src/movie_common.h
SHADER_LIB = build/translator/x86_64-pc-windows-gnu/release/libcbshader.a
LIBS := $(SHADER_LIB) -lmfuuid -lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization $(LIBS)

$(VK_HEADERS)/.ready: $(VULKAN_INCLUDE)/vulkan/vulkan_core.h scripts/windows-gpu.mk
	mkdir -p $(VK_HEADERS)
	cp -R "$(VULKAN_INCLUDE)/vulkan" "$(VULKAN_INCLUDE)/vk_video" $(VK_HEADERS)/
	touch $@

# A packager may remap paths with Rust flags after a regular CLI build.
# Let Cargo recheck its fingerprints even when no sources have changed.
ifneq ($(WIN_APP),)
$(SHADER_LIB): FORCE
endif

$(SHADER_LIB): native-shader/Cargo.toml native-shader/Cargo.lock $(wildcard native-shader/src/*.rs) scripts/native-cargo.sh
	sh scripts/native-cargo.sh build --release --target x86_64-pc-windows-gnu
