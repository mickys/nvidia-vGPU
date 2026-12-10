$(BUILD)/test_d3d9_imgui_host: tests/test_d3d9_imgui_host.c src/um/osvgpu_umd_d3d9_buffer.inc src/um/osvgpu_umd_d3d9_stateblock.inc src/um/osvgpu_umd_d3d9_windows.inc src/um/osvgpu_umd_d3d9_stages.inc src/um/osvgpu_umd_d3d9_streams.inc src/um/osvgpu_umd_d3d9_limits.h src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_d3d9_imgui_host.c src/draw.c src/wire.c

test: $(BUILD)/test_d3d9_imgui_host
HOST_TEST_CASES += test_d3d9_imgui_host
host-test-test_d3d9_imgui_host = $(BUILD)/test_d3d9_imgui_host
