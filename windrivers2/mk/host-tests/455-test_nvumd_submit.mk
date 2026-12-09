test: $(BUILD)/test_nvumd_submit
HOST_TEST_CASES += test_nvumd_submit
host-test-test_nvumd_submit = $(BUILD)/test_nvumd_submit

$(BUILD)/test_nvumd_submit: tests/test_nvumd_submit.c include/osvgpu/nvumd_submit.h include/osvgpu/wire.h
	mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Iinclude -UNDEBUG -o $@ $<
