test: $(BUILD)/test_vk653_vertex_index
HOST_TEST_CASES += test_vk653_vertex_index
host-test-test_vk653_vertex_index = $(BUILD)/test_vk653_vertex_index
$(BUILD)/test_vk653_vertex_index: tests/test_vk653_vertex_index.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/spirv_graphics.h
	mkdir -p "$(BUILD)"
	$(CC) $(CFLAGS) $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =1,$(vk653-clear-switches))) -o "$@" $< src/draw.c src/wire.c
