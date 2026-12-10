test: $(BUILD)/test_convert660
HOST_TEST_CASES += test_convert660
host-test-test_convert660 = LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1 MESA_SHADER_CACHE_DISABLE=true $(BUILD)/test_convert660
# Keep the layout/packet checks available in the verified host-only view.
# Probe the actual linker view, since the host can have libraries outside it.
convert660-gl-libs := -l:libEGL.so.1 -l:libGLESv2.so.2
$(BUILD)/test_convert660: tests/test_convert660.c tests/convert660_shader.h include/osvgpu/plane_views.h src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) mk/host-tests/457-test_convert660.mk $(BUILD)/host-test-switch.config
	mkdir -p $(BUILD)
	@gl=0; libs=; \
	  if printf 'int main(void) { return 0; }\n' | $(CC) -x c - -o /dev/null $(convert660-gl-libs) >/dev/null 2>&1; then gl=1; fi; \
	  if test "$$gl" = 1; then libs='$(convert660-gl-libs)'; fi; \
	  $(CC) $(CFLAGS) -DOSVGPU_INTERNAL_PLANE_VIEWS=1 -DCONVERT660_GL=$$gl -o $@ $< src/draw.c src/wire.c $$libs -lm
