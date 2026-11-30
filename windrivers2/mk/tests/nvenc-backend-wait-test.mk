# What the NVENC backend reads back while the encoder waits (card #181). Not in
# make test: like osvgpu-nvenc-test.exe it needs the reference encoder's headers
# (OSVGPU_NVENC_REFERENCE and OSVGPU_NVENC_VENDOR). Run the .exe under Wine or
# on Windows.
.PHONY: nvenc-backend-wait-test
nvenc-backend-wait-test: $(BUILD)/test_nvenc_backend_wait.exe

$(BUILD)/test_nvenc_backend_wait.exe: tests/test_nvenc_backend_wait.c src/um/nvenc/osvgpu_nvenc_backend.c \
    src/um/nvenc/osvgpu_nvenc_backend.h include/osvgpu/escape.h include/osvgpu/umd_protocol.h Makefile mk/tests/nvenc-backend-wait-test.mk
	test -f "$(OSVGPU_NVENC_REFERENCE)/src/channel.h" -a -f "$(OSVGPU_NVENC_VENDOR)/open-gpu-doc/classes/video/nvenc_drv.h"
	@mkdir -p "$(@D)"
	$(WINCC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter -Iinclude -Isrc/um/nvenc/compat \
	  -isystem "$(OSVGPU_NVENC_REFERENCE)/src" \
	  -isystem "$(OSVGPU_NVENC_VENDOR)/open-gpu-kernel-modules/src/common/sdk/nvidia/inc" \
	  -isystem "$(OSVGPU_NVENC_VENDOR)/open-gpu-kernel-modules/src/nvidia/arch/nvalloc/unix/include" \
	  -isystem "$(OSVGPU_NVENC_VENDOR)/open-gpu-doc/classes/video" \
	  -idirafter "$(SDK_SHARED)" -idirafter "$(WDK_SHARED)" -static -o "$@" tests/test_nvenc_backend_wait.c
