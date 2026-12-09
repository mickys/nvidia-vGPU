# NVIDIA's CUDA allocations up to 64 MiB through the host transport of a
# GPU-MMU build (cards #602, #607). Two revert controls must fail: the GPUMMU=0
# build and the 32 MiB limit (OSVGPU_NVUMD_ALLOC_MAX_PAGES=8192).
$(BUILD)/test_nvumd_transport: src/wire.c tests/test_nvumd_transport.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS) mk/host-tests/055-test_nvumd_transport.mk
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=1 -o $@ src/wire.c tests/test_nvumd_transport.c
$(BUILD)/test_nvumd_transport_revert: src/wire.c tests/test_nvumd_transport.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS) mk/host-tests/055-test_nvumd_transport.mk
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=0 -o $@ src/wire.c tests/test_nvumd_transport.c
.PHONY: test-nvumd-transport-revert
test-nvumd-transport-revert: $(BUILD)/test_nvumd_transport_revert $(BUILD)/test_nvumd_transport_revert32
	! $(BUILD)/test_nvumd_transport_revert
	! $(BUILD)/test_nvumd_transport_revert32
$(BUILD)/test_nvumd_transport_revert32: src/wire.c tests/test_nvumd_transport.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS) mk/host-tests/055-test_nvumd_transport.mk
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=1 -DOSVGPU_NVUMD_ALLOC_MAX_PAGES=8192u -o $@ src/wire.c tests/test_nvumd_transport.c
test: $(BUILD)/test_nvumd_transport test-nvumd-transport-revert
HOST_TEST_CASES += test_nvumd_transport
host-test-test_nvumd_transport = $(BUILD)/test_nvumd_transport
