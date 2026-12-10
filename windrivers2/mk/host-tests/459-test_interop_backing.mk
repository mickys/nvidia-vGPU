test: $(BUILD)/interop_backing_off $(BUILD)/interop_backing_on
HOST_TEST_CASES += interop_backing
host-test-interop_backing = $(BUILD)/interop_backing_off && $(BUILD)/interop_backing_on

$(BUILD)/interop_backing_on: private BACKING_FLAGS := -DOSVGPU_INTERNAL_INTEROP_BACKING=1 -DEXPECT_BACKING=1
$(BUILD)/interop_backing_off: private BACKING_FLAGS := -DEXPECT_BACKING=0
$(BUILD)/interop_backing_on $(BUILD)/interop_backing_off: tests/test_interop_backing.c include/osvgpu/interop_backing.h include/osvgpu/umd_protocol.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Iinclude -UNDEBUG $(BACKING_FLAGS) -o $@ $<
