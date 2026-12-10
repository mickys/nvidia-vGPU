# Host probes. Run from the upstream DirectX HLSL directory.
.PHONY: compiler-sunshine-test
compiler-sunshine-test: $(BUILD)/test_compiler_sunshine.exe

$(BUILD)/test_compiler_sunshine.exe: tests/test_compiler_sunshine.c $(BUILD)/sunshine_cursor_fixture_ps.hlsl include/osvgpu/compiler.h include/osvgpu/shader.h Makefile mk/tests/sunshine-shader-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -Iinclude -o "$@" $< -ld3dcompiler_47 -ldxguid

.PHONY: sunshine-planes-test
sunshine-planes-test: $(BUILD)/test_sunshine_planes.exe

$(BUILD)/test_sunshine_planes.exe: tests/test_sunshine_planes.cpp Makefile mk/tests/sunshine-shader-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" $< -ld3d11 -ld3dcompiler_47

$(BUILD)/sunshine_cursor_fixture_ps.hlsl: tests/shaders/sunshine_cursor_fixture_ps.hlsl
	@mkdir -p "$(@D)"
	cp "$<" "$@"

.PHONY: sunshine-chain-test
sunshine-chain-test: $(BUILD)/sunshine_chain_680.exe

$(BUILD)/sunshine_chain_680.exe: tests/sunshine_chain_680.cpp tests/sunshine_chain_680_hlsl.inc include/osvgpu/wire.h Makefile mk/tests/sunshine-shader-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -Iinclude -o "$@" $< -ld3d11 -ldxgi -ld3dcompiler_47 -ldwmapi -lgdi32 -luser32

# Use the same compiler payload as the d3d12-probe package. The gate and
# native artifact builder expose its verified runtime DLLs in the toolchain.
SUNSHINE_COMPILER_RUNTIME_DIR ?= $(if $(ROUNDS_DRIVER_TOOLCHAIN),$(ROUNDS_DRIVER_TOOLCHAIN)/shader-compiler,$(VULKAN_FIXTURE_COMPILER_DIR))
sunshine-compiler-runtime := libgcc_s_seh-1.dll libvkd3d-shader-1.dll

$(BUILD)/osvgpu-shader-compiler.dll: src/compiler/package/d3d12-x64.pe
	@mkdir -p "$(@D)"
	cp "$<" "$@"

ifneq ($(strip $(SUNSHINE_COMPILER_RUNTIME_DIR)),)
$(addprefix $(BUILD)/,$(sunshine-compiler-runtime)): $(BUILD)/%.dll: $(SUNSHINE_COMPILER_RUNTIME_DIR)/%.dll
	@mkdir -p "$(@D)"
	cp "$<" "$@"
else
$(addprefix $(BUILD)/,$(sunshine-compiler-runtime)):
	@echo "Set SUNSHINE_COMPILER_RUNTIME_DIR to the compiler runtime DLL directory" >&2
	@exit 1
endif
