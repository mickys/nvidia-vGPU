# Route hardware publication and snapshot observation to the host fixture.
$(BUILD)/fake-wdk/fence-miniport.inc: src/kmd/wddm.c mk/host-tests/420-c_test_wddm_fence_notification.mk
	mkdir -p $(BUILD)/fake-wdk
	sed -e '/^static VOID osvgpu_wddm_queue_graphics_snapshot(/i #include "fence-fixture.h"' \
	    -e '/^static /!s/\([^[:alnum:]_]\)osvgpu_wddm_\(queue_graphics_snapshot\|queue_graphics_timeout_snapshot\|start_graphics_packet\)(/\1fence_\2(/g' $< > $@

	@if sed '/^static /d' $@ | grep -Eq 'osvgpu_wddm_(queue_graphics_snapshot|queue_graphics_timeout_snapshot|start_graphics_packet)[[:space:]]*\('; then \
	    printf '%s\n' 'Unredirected fence fixture call' >&2; rm -f $@; exit 1; \
	fi

$(BUILD)/fake-wdk/test_wddm_fence_notification.o: tests/host/test_wddm_fence_notification.c \
		$(BUILD)/fake-wdk/fence-miniport.inc $(BUILD)/fake-wdk/switch.config
	$(subst $(FAKE_WDK_CFLAGS),$(FAKE_WDK_CFLAGS) -pthread -Isrc/kmd -I$(BUILD)/fake-wdk,$(fake-wdk-compile))

$(BUILD)/c_test_wddm_fence_notification: $(BUILD)/fake-wdk/test_wddm_fence_notification.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) -pthread $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_wddm_fence_notification
HOST_TEST_CASES += c_test_wddm_fence_notification
C_HOST_TEST_CASES += c_test_wddm_fence_notification
host-test-c_test_wddm_fence_notification = $(BUILD)/c_test_wddm_fence_notification
