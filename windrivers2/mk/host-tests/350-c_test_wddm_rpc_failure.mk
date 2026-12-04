# The legacy RPC suite exercises the capture receipt with capture enabled.
RPC_CAPTURE_CFLAGS = $(filter-out -DOSVGPU_INTERNAL_SCREEN_CAPTURE=%,$(FAKE_WDK_CFLAGS)) \
	-DOSVGPU_INTERNAL_SCREEN_CAPTURE=1

$(BUILD)/fake-wdk/test_wddm_rpc_failure.o: tests/host/test_wddm_rpc_failure.c $(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(RPC_CAPTURE_CFLAGS),$(fake-wdk-compile))

$(BUILD)/fake-wdk/rpc_capture_wire.o: src/wire.c $(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(RPC_CAPTURE_CFLAGS),$(fake-wdk-compile))

$(BUILD)/c_test_wddm_rpc_failure: $(BUILD)/fake-wdk/test_wddm_rpc_failure.o \
		$(BUILD)/fake-wdk/rpc_capture_wire.o $(filter-out $(BUILD)/fake-wdk/wire.o,$(FAKE_WDK_OBJECTS)) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test: $(BUILD)/c_test_wddm_rpc_failure
test-c: $(BUILD)/c_test_wddm_rpc_failure
HOST_TEST_CASES += c_test_wddm_rpc_failure
C_HOST_TEST_CASES += c_test_wddm_rpc_failure
host-test-c_test_wddm_rpc_failure = $(BUILD)/c_test_wddm_rpc_failure
