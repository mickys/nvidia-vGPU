ADOPT_SANITIZERS := -fsanitize=address,undefined -fno-sanitize-recover=undefined

$(BUILD)/fake-wdk/test_wddm_same_boot_adopt.o: tests/host/test_wddm_same_boot_adopt.c \
		$(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(FAKE_WDK_CFLAGS) $(ADOPT_SANITIZERS) -fno-pie -UOSVGPU_INTERNAL_SAME_BOOT_ADOPT -DOSVGPU_INTERNAL_SAME_BOOT_ADOPT=1,$(fake-wdk-compile))

$(BUILD)/c_test_wddm_same_boot_adopt: $(BUILD)/fake-wdk/test_wddm_same_boot_adopt.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(ADOPT_SANITIZERS) $(CTEST_LSAN_FLAGS) -no-pie -o $@ $^

test test-c: $(BUILD)/c_test_wddm_same_boot_adopt
HOST_TEST_CASES += c_test_wddm_same_boot_adopt
C_HOST_TEST_CASES += c_test_wddm_same_boot_adopt
host-test-c_test_wddm_same_boot_adopt = $(BUILD)/c_test_wddm_same_boot_adopt

# Card #601: the same replay with StartDevice reading the host's GR geometry
# (function 156), as GPU-MMU builds do. The fake WDK cannot build the GPU-MMU
# miniport, so only that read is switched on (OSVGPU_WDDM_NVUMD_GEOMETRY).
$(BUILD)/fake-wdk/test_wddm_same_boot_adopt_geometry.o: tests/host/test_wddm_same_boot_adopt.c \
		$(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(FAKE_WDK_CFLAGS) $(ADOPT_SANITIZERS) -fno-pie -UOSVGPU_INTERNAL_SAME_BOOT_ADOPT -DOSVGPU_INTERNAL_SAME_BOOT_ADOPT=1 -DOSVGPU_WDDM_NVUMD_GEOMETRY=1,$(fake-wdk-compile))

$(BUILD)/c_test_wddm_same_boot_adopt_geometry: $(BUILD)/fake-wdk/test_wddm_same_boot_adopt_geometry.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(ADOPT_SANITIZERS) $(CTEST_LSAN_FLAGS) -no-pie -o $@ $^

test test-c: $(BUILD)/c_test_wddm_same_boot_adopt_geometry
HOST_TEST_CASES += c_test_wddm_same_boot_adopt_geometry
C_HOST_TEST_CASES += c_test_wddm_same_boot_adopt_geometry
host-test-c_test_wddm_same_boot_adopt_geometry = $(BUILD)/c_test_wddm_same_boot_adopt_geometry
