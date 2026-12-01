# The shared texture header with OSVGPU_INTERNAL_D3D9_HAL=1 (card #269): a host
# test, part of make test whatever the switch says.
.PHONY: d3d9-opaque-view-test
test: d3d9-opaque-view-test
d3d9-opaque-view-test: $(BUILD)/test_d3d9_opaque_view
	$(BUILD)/test_d3d9_opaque_view

$(BUILD)/test_d3d9_opaque_view: tests/test_d3d9_opaque_view.c include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h include/osvgpu/draw.h include/osvgpu/wire.h Makefile mk/tests/d3d9-opaque-view.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -o $@ $<
