$(BUILD)/fake-wdk/test_hdr_scanout.o: tests/host/test_hdr_scanout.c src/kmd/wddm.c src/kmd/osvgpu_wddm_mpo.inc $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_hdr_scanout: $(BUILD)/fake-wdk/test_hdr_scanout.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_hdr_scanout
HOST_TEST_CASES += c_test_hdr_scanout
C_HOST_TEST_CASES += c_test_hdr_scanout
host-test-c_test_hdr_scanout = $(BUILD)/c_test_hdr_scanout
