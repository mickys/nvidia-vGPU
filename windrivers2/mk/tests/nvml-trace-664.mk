WINAR ?= x86_64-w64-mingw32-ar
NVML_TRACE_DLL ?= $(if $(OSVGPU_NVUMD_DIR),$(OSVGPU_NVUMD_DIR)/nvml.dll)

$(BUILD)/kmtring.o: tests/kmtring/kmtring.c tests/kmtring/kmtring.h tests/kmtring/exports.inc mk/tests/nvml-trace-664.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -idirafter "$(SDK_SHARED)" -c -o "$@" "$<"

$(BUILD)/libkmtring.a: $(BUILD)/kmtring.o
	$(WINAR) rcs "$@" "$<"

$(BUILD)/nvml_trace_664.exe: tests/nvml_trace_664.c tests/nvml_trace_api.h tests/nvml_trace_capture.inc tests/kmtring/kmtring.h $(BUILD)/libkmtring.a mk/tests/nvml-trace-664.mk
	$(WINCC) -std=gnu11 -O2 -Wall -Wextra -Werror -idirafter "$(SDK_SHARED)" -municode -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libkmtring.a"

$(BUILD)/nvml.dll: $(NVML_TRACE_DLL)
	@test -n "$(NVML_TRACE_DLL)" || { echo "Set NVML_TRACE_DLL to the pinned NVML fixture" >&2; exit 1; }
	@mkdir -p "$(@D)"
	cp "$<" "$@"
