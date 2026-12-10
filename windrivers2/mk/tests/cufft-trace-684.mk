# The lane kit supplies the pinned cuFFT DLLs and public SDK headers separately.
CUFFT_TRACE_INCLUDES ?= $(if $(CUDA_FIXTURE_DIR),$(CUDA_FIXTURE_DIR)/include)
CUFFT_TRACE_DLL_DIR ?= $(CUDA_FIXTURE_DIR)
CUFFT_TRACE_DLL ?= $(if $(CUFFT_TRACE_DLL_DIR),$(CUFFT_TRACE_DLL_DIR)/cufft64_11.dll)

$(BUILD)/cufft_trace_684.exe: tests/cufft_trace_684.c include/osvgpu/nvumd_alloc.h include/osvgpu/nvumd_escape.h include/osvgpu/nvumd_record.h mk/tests/cufft-trace-684.mk
	@test -n "$(CUFFT_TRACE_INCLUDES)" -a -n "$(SDK_SHARED)" || { echo "Set CUFFT_TRACE_INCLUDES and SDK_SHARED for cuFFT trace headers" >&2; exit 1; }
	@mkdir -p "$(@D)"
	$(WINCC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -Wl,--no-insert-timestamp \
	  -Iinclude -idirafter "$(SDK_SHARED)" $(foreach dir,$(CUFFT_TRACE_INCLUDES),-isystem "$(dir)") -o "$@" "$<"

$(BUILD)/cufft64_11.dll: $(CUFFT_TRACE_DLL)
	@test -n "$(CUFFT_TRACE_DLL)" || { echo "Set CUFFT_TRACE_DLL to the pinned cuFFT fixture" >&2; exit 1; }
	@mkdir -p "$(@D)"
	cp "$<" "$@"

$(BUILD)/cudart64_12.dll $(BUILD)/nvJitLink_120_0.dll: $(BUILD)/%: $(if $(CUFFT_TRACE_DLL_DIR),$(CUFFT_TRACE_DLL_DIR)/%)
	@test -n "$(CUFFT_TRACE_DLL_DIR)" || { echo "Set CUFFT_TRACE_DLL_DIR to the pinned cuFFT fixture directory" >&2; exit 1; }
	@mkdir -p "$(@D)"
	cp "$<" "$@"
