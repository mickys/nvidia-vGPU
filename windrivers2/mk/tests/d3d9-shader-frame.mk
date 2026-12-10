D3D9_FRAME_CASES := declaration vertex pixel constants sampler locks target depth blend stretch upload arithmetic flow cube raster mrt mipmap query userdraw anisotropy fill subroutine multisampler cubemips mrtdepth mrtquery fixedlight
D3D9_FRAME_PROGRAMS := $(addprefix $(BUILD)/test_d3d9_shader_frame_,$(addsuffix .exe,$(D3D9_FRAME_CASES)))

D3D9_FRAME_PROGRAMS += $(BUILD)/test_d3d9_imgui_startup.exe

.PHONY: d3d9-shader-frame-tests
d3d9-shader-frame-tests: $(D3D9_FRAME_PROGRAMS)

$(D3D9_FRAME_PROGRAMS): $(BUILD)/%.exe: tests/%.cpp tests/d3d9_shader_frame.hpp tests/d3d9_probe.hpp $(BUILD)/libnative-harness.a mk/tests/d3d9-shader-frame.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
