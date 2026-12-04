# The UMD translation unit depends on the Windows DDI. Compile its exact
# sampler functions with the same minimal host DDI declarations as the legacy test.
$(BUILD)/host/sampler_packet.inc: src/um/osvgpu_umd_stub.c mk/host-tests/452-c_test_sampler_lod.mk
	@mkdir -p "$(@D)"
	sed -n -E '/^static (double|struct osvgpu_border_color|UINT|BOOL) osvgpu_(linear_to_srgb|sampler_border|aniso_packet_mode|aniso_unrestricted_lod|sampler_packet)\(/,/^}/p' $< > $@

$(BUILD)/c_test_sampler_lod: tests/host/test_sampler_lod.c tests/test_sampler_lod.c \
		$(BUILD)/host/sampler_packet.inc $(CTEST_OBJECT) $(wildcard include/osvgpu/*.h)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror $(HOST_TEST_SWITCH) -Iinclude -I$(BUILD)/host \
		$(CTEST_LSAN_FLAGS) -o $@ $< $(CTEST_OBJECT) -lm

test test-c: $(BUILD)/c_test_sampler_lod
HOST_TEST_CASES += c_test_sampler_lod
C_HOST_TEST_CASES += c_test_sampler_lod
host-test-c_test_sampler_lod = $(BUILD)/c_test_sampler_lod
