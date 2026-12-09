test: $(BUILD)/test_nvumd_context
HOST_TEST_CASES += test_nvumd_context
host-test-test_nvumd_context = $(BUILD)/test_nvumd_context

$(BUILD)/test_nvumd_context: tests/test_nvumd_context.c include/osvgpu/nvumd_context.h include/osvgpu/nvumd_record.h
	mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iinclude -UNDEBUG -o $@ $<
