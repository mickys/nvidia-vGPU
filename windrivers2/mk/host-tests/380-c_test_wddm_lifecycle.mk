# The legacy lifecycle fixture supplies successful RM object/channel and copy
# setup. Substitute only those calls in StartDevice for the host fixture.
$(BUILD)/fake-wdk/lifecycle-miniport.inc: src/kmd/wddm.c mk/host-tests/380-c_test_wddm_lifecycle.mk
	mkdir -p $(BUILD)/fake-wdk
	sed -e '/^static NTSTATUS NTAPI osvgpu_wddm_start_device(/i #include "lifecycle-setup.h"' \
	    -e '/^static NTSTATUS NTAPI osvgpu_wddm_start_device(/,/^}/s/\(osvgpu_wddm_\)\(setup_objects\|setup_system_memory\|setup_ce_channel\|run_copy\|setup_nvenc_channel\|probe_nvenc_channel\)(/lifecycle_\2(/g' $< > $@

	@if sed -n '/^static NTSTATUS NTAPI osvgpu_wddm_start_device(/,/^}/p' $@ | \
	    grep -Eq 'osvgpu_wddm_(setup_objects|setup_system_memory|setup_ce_channel|run_copy|setup_nvenc_channel|probe_nvenc_channel)[[:space:]]*\('; then \
	    printf '%s\n' 'Unredirected lifecycle fixture call' >&2; rm -f $@; exit 1; \
	fi

# Exercise the inherited-descriptor guard with same-boot adoption disabled.
$(BUILD)/fake-wdk/test_wddm_lifecycle.o: tests/host/test_wddm_lifecycle.c \
		$(BUILD)/fake-wdk/lifecycle-miniport.inc $(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(FAKE_WDK_CFLAGS) -UOSVGPU_INTERNAL_SAME_BOOT_ADOPT -DOSVGPU_INTERNAL_SAME_BOOT_ADOPT=0 -Isrc/kmd -I$(BUILD)/fake-wdk,$(fake-wdk-compile))

$(BUILD)/c_test_wddm_lifecycle: $(BUILD)/fake-wdk/test_wddm_lifecycle.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_wddm_lifecycle
HOST_TEST_CASES += c_test_wddm_lifecycle
C_HOST_TEST_CASES += c_test_wddm_lifecycle
host-test-c_test_wddm_lifecycle = $(BUILD)/c_test_wddm_lifecycle
