# Redirect the two side effects outside the timeout fixture. All timeout
# accounting, sampling and worker code is compiled from the miniport.
$(BUILD)/fake-wdk/timeout-miniport.inc: src/kmd/wddm.c mk/host-tests/454-c_test_timeout_snapshot.mk
	@mkdir -p "$(@D)"
	sed -e '/^static VOID osvgpu_wddm_graphics_timeout_worker(/,/^}/s/osvgpu_wddm_export_va_history(adapter)/timeout_ignore_va_history(adapter)/' \
	    -e '/^static VOID osvgpu_wddm_queue_graphics_timeout_snapshot(/,/^}/s/osvgpu_ringlog_append(/timeout_ignore_ringlog(/' $< > $@

$(BUILD)/fake-wdk/test_timeout_snapshot.o: tests/host/test_timeout_snapshot.c \
		$(BUILD)/fake-wdk/timeout-miniport.inc $(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(FAKE_WDK_CFLAGS) -Isrc/kmd -I$(BUILD)/fake-wdk,$(fake-wdk-compile))

$(BUILD)/c_test_timeout_snapshot: $(BUILD)/fake-wdk/test_timeout_snapshot.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -Wl,--wrap=IoQueueWorkItem,--wrap=KeDelayExecutionThread,--wrap=ZwSetValueKey -o $@ $^

test test-c: $(BUILD)/c_test_timeout_snapshot
HOST_TEST_CASES += c_test_timeout_snapshot
C_HOST_TEST_CASES += c_test_timeout_snapshot
host-test-c_test_timeout_snapshot = $(BUILD)/c_test_timeout_snapshot
