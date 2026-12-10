test: $(BUILD)/test_mgmt_escapes_on $(BUILD)/test_mgmt_escapes_off
HOST_TEST_CASES += test_mgmt_escapes_on test_mgmt_escapes_off
host-test-test_mgmt_escapes_on = $(BUILD)/test_mgmt_escapes_on
host-test-test_mgmt_escapes_off = $(BUILD)/test_mgmt_escapes_off
$(BUILD)/test_mgmt_escapes_on $(BUILD)/test_mgmt_escapes_off: tests/test_mgmt_escapes.c tests/mgmt_escape_inputs.h include/osvgpu/nvumd_escape.h include/osvgpu/nvumd_geometry.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UNDEBUG -DOSVGPU_INTERNAL_NV_MGMT_ESCAPES=$(if $(filter %_on,$@),1,0) -o $@ $<
