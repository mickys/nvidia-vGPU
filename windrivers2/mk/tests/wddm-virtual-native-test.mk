# Guest runner for virtual submission through D3DKMT (card #167). Not in make
# test: it needs a miniport built with OSVGPU_INTERNAL_GPUMMU=1. Its --copy case
# (card #264) encodes the copy with src/wire.c, built here as C.
.PHONY: wddm-virtual-native-test
wddm-virtual-native-test: $(BUILD)/test_wddm_virtual_native.exe

WDDM_VIRTUAL_NATIVE_C := $(BUILD)/wddm_virtual_native_wire.o $(BUILD)/wddm_virtual_copy_words.o

$(BUILD)/wddm_virtual_native_wire.o: src/wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h \
    include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/wddm-virtual-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Iinclude -c -o "$@" src/wire.c

$(BUILD)/wddm_virtual_copy_words.o: tests/wddm_virtual_copy_words.c tests/wddm_virtual_copy_words.h include/osvgpu/wire.h \
    Makefile mk/tests/wddm-virtual-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -Itests -c -o "$@" tests/wddm_virtual_copy_words.c

$(BUILD)/test_wddm_virtual_native.exe: tests/test_wddm_virtual_native.cpp $(BUILD)/libnative-harness.a src/um/osvgpu_vulkan_wddm.hpp \
    include/osvgpu/wire.h include/osvgpu/escape.h tests/wddm_virtual_copy_words.h $(WDDM_VIRTUAL_NATIVE_C) Makefile mk/tests/wddm-virtual-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY \
	  -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" -o "$@" tests/test_wddm_virtual_native.cpp $(WDDM_VIRTUAL_NATIVE_C) $(BUILD)/libnative-harness.a -lgdi32 -ldxgi -ldxguid -ladvapi32 -lbcrypt

# The --copy sequence offline, through the method stand-in (card #264).
.PHONY: test-wddm-virtual-copy-words
test-wddm-virtual-copy-words: $(BUILD)/test_wddm_virtual_copy_words
	$(BUILD)/test_wddm_virtual_copy_words
test: test-wddm-virtual-copy-words

$(BUILD)/test_wddm_virtual_copy_words: tests/test_wddm_virtual_copy_words.c \
    tests/wddm_virtual_copy_words.c tests/wddm_virtual_copy_words.h tests/standin_methods.inc \
    src/wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h \
    $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/wddm-virtual-native-test.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Itests -o "$@" src/wire.c tests/wddm_virtual_copy_words.c \
	  tests/test_wddm_virtual_copy_words.c

# Card #29 native D3D12 committed-buffer qualification probe.
$(BUILD)/probe29e.exe: tests/probe29e.cpp $(BUILD)/libnative-harness.a mk/tests/wddm-virtual-native-test.mk
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -luuid
