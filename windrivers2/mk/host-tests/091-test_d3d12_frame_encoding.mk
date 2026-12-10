test: $(BUILD)/test_d3d12_frame_encoding
HOST_TEST_CASES += test_d3d12_frame_encoding
host-test-test_d3d12_frame_encoding = $(BUILD)/test_d3d12_frame_encoding
$(BUILD)/test_d3d12_frame_encoding: tests/test_d3d12_frame_encoding.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/texture.h
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -DOSVGPU_INTERNAL_D3D12=1 -o "$@" $< src/draw.c src/wire.c

.PHONY: d3d12-package-test
d3d12-package-test:
	python3 tests/test_d3d12_package.py "$(OSVGPU_PACKAGE_DIR)"

test: $(BUILD)/test_d3d12_imgui_encoding
HOST_TEST_CASES += test_d3d12_imgui_encoding
host-test-test_d3d12_imgui_encoding = $(BUILD)/test_d3d12_imgui_encoding
$(BUILD)/test_d3d12_imgui_encoding: tests/test_d3d12_imgui_encoding.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/texture.h
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -DOSVGPU_INTERNAL_D3D12=1 -o "$@" $< src/draw.c src/wire.c
