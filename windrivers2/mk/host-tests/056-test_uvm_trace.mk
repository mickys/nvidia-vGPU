HOST_TEST_CASES += test_uvm_trace
define host-test-test_uvm_trace
$(CC) $(CFLAGS) tests/test_uvm_trace.c -o $(BUILD)/test_uvm_trace
$(BUILD)/test_uvm_trace
endef
