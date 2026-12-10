test: $(BUILD)/test_media_rm
HOST_TEST_CASES += test_media_rm
host-test-test_media_rm = $(BUILD)/test_media_rm
$(BUILD)/test_media_rm: tests/test_media_rm.c include/osvgpu/nvumd_escape.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UNDEBUG -o $@ $<
