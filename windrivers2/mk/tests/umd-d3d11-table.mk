.PHONY: test-umd-d3d11-table
test-umd-d3d11-table: $(BUILD)/test_umd_d3d11_table.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_umd_d3d11_table.exe

# The driver compiled into the test with the D3D11 device table switch on (card #284).
$(BUILD)/test_umd_d3d11_table.exe: tests/test_umd_d3d11_table.c tests/test_umd_d3d11_table_slots.inc tests/test_umd_d3d11_compute.inc tests/test_umd_video.inc tests/test_dwm_fl11_sequence.inc tests/test_fl11_creation.inc tests/d3d11_compute_cases.h $(UMD_SOURCES) $(UMD_HEADERS) $(DRAW_INTERNAL_HEADERS) $(BUILD)/umd-trace.config Makefile mk/tests/umd-d3d11-table.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_DDI_TRACE=0 \
	  -DOSVGPU_EXPERIMENTAL_D3D10_1=$(OSVGPU_EXPERIMENTAL_D3D10_1) \
	  -DOSVGPU_INTERNAL_D3D11_DDI=1 -DOSVGPU_INTERNAL_D3D11_FL11=$(OSVGPU_INTERNAL_D3D11_FL11) \
	  -DOSVGPU_INTERNAL_D3D11_COMPUTE=$(OSVGPU_INTERNAL_D3D11_COMPUTE) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ld3dcompiler_47 -ladvapi32

.PHONY: dwm-fl11-sequence
dwm-fl11-sequence: $(BUILD)/test_umd_d3d11_table.exe
	$(WINDOWS_TEST_RUNNER) "$<" --dwm-fl11-sequence
