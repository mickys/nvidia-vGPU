# The test records the calls from each registered DDI with the trace switch
# fixed at both values, regardless of the driver build's feature switches.
DDI_TEST_CFLAGS = $(filter-out -DOSVGPU_INTERNAL_SHARED_MAP_TRACE=%,$(FAKE_WDK_CFLAGS)) \
	-finstrument-functions -fno-inline

$(BUILD)/fake-wdk/test_wddm_ddi_table.o: tests/host/test_wddm_ddi_table.c \
		$(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(DDI_TEST_CFLAGS) -DOSVGPU_INTERNAL_SHARED_MAP_TRACE=0,$(fake-wdk-compile))

$(BUILD)/fake-wdk/test_wddm_ddi_table_trace.o: tests/host/test_wddm_ddi_table.c \
		$(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(DDI_TEST_CFLAGS) -DOSVGPU_INTERNAL_SHARED_MAP_TRACE=1 \
		-DDriverEntry=ddi_trace_driver_entry \
		-Dosvgpu_wddm_prepare_texture_backing=ddi_trace_prepare_texture_backing \
		-Dosvgpu_wddm_stage_grass_texture_pool=ddi_trace_stage_grass_texture_pool,$(fake-wdk-compile))

$(BUILD)/c_test_wddm_ddi_table: $(BUILD)/fake-wdk/test_wddm_ddi_table.o \
		$(BUILD)/fake-wdk/test_wddm_ddi_table_trace.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_wddm_ddi_table
HOST_TEST_CASES += c_test_wddm_ddi_table
C_HOST_TEST_CASES += c_test_wddm_ddi_table
host-test-c_test_wddm_ddi_table = $(BUILD)/c_test_wddm_ddi_table
