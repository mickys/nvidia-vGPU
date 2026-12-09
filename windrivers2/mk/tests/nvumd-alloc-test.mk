# Guest check of NVIDIA's CUDA allocation descriptor on osvgpu (card #596). Not in
# make test: it needs a miniport built with OSVGPU_INTERNAL_GPUMMU=1.
.PHONY: nvumd-alloc-test
nvumd-alloc-test: $(BUILD)/test_nvumd_alloc.exe
$(BUILD)/test_nvumd_alloc.exe: tests/test_nvumd_alloc.cpp src/um/osvgpu_vulkan_wddm.hpp \
    include/osvgpu/nvumd_alloc.h include/osvgpu/nvumd_record.h Makefile mk/tests/nvumd-alloc-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY \
	  -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" -o "$@" tests/test_nvumd_alloc.cpp -lgdi32 -ldxgi -ldxguid -ladvapi32 -lbcrypt
