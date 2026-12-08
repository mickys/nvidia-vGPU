# Which driver call removes the device in Edge's GPU process (card #586).
$(BUILD)/test_edge_gpu_ddi_trace.exe: tests/test_edge_gpu_ddi_trace.c Makefile mk/tests/edge-gpu-ddi-trace.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<"
