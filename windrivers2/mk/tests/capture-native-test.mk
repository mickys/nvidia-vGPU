# Guest runner for the colour pass on the GPU (card #186). Not in make test:
# it needs a miniport built with the compute switches.
.PHONY: capture-native-test
capture-native-test: $(BUILD)/test_wddm_capture_native.exe

$(BUILD)/test_wddm_capture_native.exe: tests/test_wddm_capture_native.cpp $(BUILD)/libnative-harness.a src/capture_program.c \
    include/osvgpu/capture_program.h src/um/nvenc/osvgpu_nvenc_blocklinear.c src/um/osvgpu_vulkan_wddm.hpp \
    include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/spirv_compute.h tests/compat/blocklinear.h Makefile mk/tests/capture-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -c -o "$(BUILD)/capture_program_native.obj" src/capture_program.c
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -Itests/compat -c -o "$(BUILD)/capture_blocklinear_native.obj" src/um/nvenc/osvgpu_nvenc_blocklinear.c
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY \
	  -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" -o "$@" tests/test_wddm_capture_native.cpp \
	  "$(BUILD)/capture_program_native.obj" "$(BUILD)/capture_blocklinear_native.obj" $(BUILD)/libnative-harness.a -lgdi32 -ldxgi -ldxguid
