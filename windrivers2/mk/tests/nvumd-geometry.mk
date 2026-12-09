.PHONY: test-nvumd-geometry
test-nvumd-geometry: $(BUILD)/test_nvumd_geometry
	"$<"

test: test-nvumd-geometry

$(BUILD)/test_nvumd_geometry: tests/test_nvumd_geometry.c include/osvgpu/nvumd_geometry.h tests/nvumd_geometry_fixture.h mk/tests/nvumd-geometry.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Itests -o "$@" "$<"
