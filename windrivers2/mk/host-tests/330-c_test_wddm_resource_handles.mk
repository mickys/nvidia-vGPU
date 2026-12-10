# The unmodified miniport sources built for the host against the fake kernel
# in tests/host (card PT-37; see tests/host/README.md). Later C suites reuse
# FAKE_WDK_CFLAGS and FAKE_WDK_OBJECTS. Each binary prints CASE/SUITE lines.
# Clang's Windows MSVC target uses relaxed aliasing for the shipped miniport.
FAKE_WDK_CFLAGS := -std=gnu11 -fshort-wchar -fms-extensions -Wall -Wextra -Werror \
	-fno-strict-aliasing -Wno-multichar -Iinclude -Itests/host -Itests/host/fake -Itests/host/fake/include \
	-DDXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM2_9 -DOSVGPU_WDDM_MINIPORT \
	$(call feature_defines,$(SYS_FEATURE_SWITCHES))
FAKE_WDK_OBJECTS := $(BUILD)/fake-wdk/fakewdk.o $(BUILD)/fake-wdk/wire.o \
	$(BUILD)/fake-wdk/draw.o $(BUILD)/fake-wdk/osvgpu_wddm_stretch.o
fake-wdk-compile = mkdir -p $(BUILD)/fake-wdk && $(CC) $(FAKE_WDK_CFLAGS) -MMD -MP -c -o $@ $<

# Rebuild when a driver feature switch changes value.
$(BUILD)/fake-wdk/switch.config: FORCE
	mkdir -p $(BUILD)/fake-wdk
	@set -e; tmp="$@.tmp.$$$$"; trap 'rm -f "$$tmp"' 0; \
	  printf '%s\n' '$(call feature_defines,$(SYS_FEATURE_SWITCHES))' > "$$tmp"; \
	  cmp -s "$$tmp" "$@" || mv "$$tmp" "$@"

$(BUILD)/fake-wdk/fakewdk.o: tests/host/fake/fakewdk.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)
$(BUILD)/fake-wdk/wire.o: src/wire.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)
$(BUILD)/fake-wdk/draw.o: src/draw.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)
$(BUILD)/fake-wdk/osvgpu_wddm_stretch.o: src/kmd/osvgpu_wddm_stretch.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)
$(BUILD)/fake-wdk/test_wddm_resource_handles.o: tests/host/test_wddm_resource_handles.c \
		$(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_wddm_resource_handles: $(BUILD)/fake-wdk/test_wddm_resource_handles.o \
		$(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

-include $(wildcard $(BUILD)/fake-wdk/*.d)

test: $(BUILD)/c_test_wddm_resource_handles
test-c: $(BUILD)/c_test_wddm_resource_handles
HOST_TEST_CASES += c_test_wddm_resource_handles
C_HOST_TEST_CASES += c_test_wddm_resource_handles
host-test-c_test_wddm_resource_handles = $(BUILD)/c_test_wddm_resource_handles

# Exercise the opt-in allocator through CreateAllocation and the fake RM doorbell.
nvumd-big-flags = -UOSVGPU_INTERNAL_NONLOCAL_BUDGET -DOSVGPU_INTERNAL_NONLOCAL_BUDGET=1 \
    -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=1 \
    -UOSVGPU_INTERNAL_NVUMD_BIG_ALLOC -DOSVGPU_INTERNAL_NVUMD_BIG_ALLOC=1
nvumd-big-flags += -UOSVGPU_INTERNAL_NVUMD_SUBMIT -DOSVGPU_INTERNAL_NVUMD_SUBMIT=1 \
    -UOSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD -DOSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD=1 \
    -UOSVGPU_INTERNAL_ALLOC_FAIL_SCOPED -DOSVGPU_INTERNAL_ALLOC_FAIL_SCOPED=1
$(BUILD)/fake-wdk/nvumd-big-handles.o: tests/host/test_wddm_resource_handles.c $(BUILD)/fake-wdk/switch.config
	$(CC) $(FAKE_WDK_CFLAGS) $(nvumd-big-flags) -MMD -MP -c -o $@ $<
$(BUILD)/fake-wdk/nvumd-big-wire.o: src/wire.c $(BUILD)/fake-wdk/switch.config
	$(CC) $(FAKE_WDK_CFLAGS) $(nvumd-big-flags) -MMD -MP -c -o $@ $<
$(BUILD)/c_test_nvumd_big: $(BUILD)/fake-wdk/nvumd-big-handles.o $(BUILD)/fake-wdk/nvumd-big-wire.o \
    $(filter-out $(BUILD)/fake-wdk/wire.o,$(FAKE_WDK_OBJECTS)) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^
test: $(BUILD)/c_test_nvumd_big
HOST_TEST_CASES += c_test_nvumd_big
host-test-c_test_nvumd_big = $(BUILD)/c_test_nvumd_big --case test_nvumd_256m_four_chunks && $(BUILD)/c_test_nvumd_big --case test_segment_budget_groups

HOST_TEST_CASES += c_test_nvumd_scoped
host-test-c_test_nvumd_scoped = $(BUILD)/c_test_nvumd_big --case test_scoped_nvumd_failure


$(BUILD)/fake-wdk/nvdec-handles.o: tests/host/test_wddm_resource_handles.c $(BUILD)/fake-wdk/switch.config
	$(CC) $(FAKE_WDK_CFLAGS) $(nvumd-big-flags) -UOSVGPU_INTERNAL_NVDEC_KIND80 -DOSVGPU_INTERNAL_NVDEC_KIND80=1 -MMD -MP -c -o $@ $<
$(BUILD)/c_test_nvdec_kind80: $(BUILD)/fake-wdk/nvdec-handles.o $(BUILD)/fake-wdk/nvumd-big-wire.o \
    $(filter-out $(BUILD)/fake-wdk/wire.o,$(FAKE_WDK_OBJECTS)) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^
test: $(BUILD)/c_test_nvdec_kind80
HOST_TEST_CASES += nvdec_kind80_off nvdec_kind80_on
host-test-nvdec_kind80_off = $(BUILD)/c_test_nvumd_big --case test_nvdec_kind80
host-test-nvdec_kind80_on = $(BUILD)/c_test_nvdec_kind80 --case test_nvdec_kind80

$(BUILD)/fake-wdk/cuvid-handles.o: tests/host/test_wddm_resource_handles.c $(BUILD)/fake-wdk/switch.config
	$(CC) $(FAKE_WDK_CFLAGS) $(nvumd-big-flags) -UOSVGPU_INTERNAL_NVUMD_SUBMIT -DOSVGPU_INTERNAL_NVUMD_SUBMIT=1 -UOSVGPU_DIAGNOSTIC_NVESC_DISCOVER -DOSVGPU_DIAGNOSTIC_NVESC_DISCOVER=1 -MMD -MP -c -o $@ $<
$(BUILD)/c_test_cuvid_kind80: $(BUILD)/fake-wdk/cuvid-handles.o $(BUILD)/fake-wdk/nvumd-big-wire.o \
    $(filter-out $(BUILD)/fake-wdk/wire.o,$(FAKE_WDK_OBJECTS)) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^
test: $(BUILD)/c_test_cuvid_kind80
HOST_TEST_CASES += c_test_cuvid_kind80
host-test-c_test_cuvid_kind80 = $(BUILD)/c_test_cuvid_kind80 --case test_cuvid_kind80
