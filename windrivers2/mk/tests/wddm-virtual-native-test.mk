# Guest runner for virtual submission through D3DKMT (card #167). Not in make
# test: it needs a miniport built with OSVGPU_INTERNAL_GPUMMU=1.
.PHONY: wddm-virtual-native-test
wddm-virtual-native-test: $(BUILD)/test_wddm_virtual_native.exe

$(BUILD)/test_wddm_virtual_native.exe: tests/test_wddm_virtual_native.cpp src/um/osvgpu_vulkan_wddm.hpp \
    include/osvgpu/wire.h Makefile mk/tests/wddm-virtual-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY \
	  -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" -o "$@" tests/test_wddm_virtual_native.cpp -lgdi32 -ldxgi -ldxguid -ladvapi32 -lbcrypt
