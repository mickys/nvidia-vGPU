.PHONY: edge-gpu-trace-test
edge-gpu-trace-test: $(BUILD)/test_edge_gpu_trace.exe

$(BUILD)/test_edge_gpu_trace.exe: tests/test_edge_gpu_trace.cpp Makefile mk/tests/edge-gpu-trace-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ldxguid
