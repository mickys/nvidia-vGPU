.PHONY: nvumd-escapes-test test-nvumd-escape-builders
nvumd-escapes-test: $(BUILD)/test_nvumd_escapes.exe
test-nvumd-escape-builders: $(BUILD)/test_nvumd_escape_builders
	"$<"

test: test-nvumd-escape-builders

$(BUILD)/test_nvumd_escape_builders: tests/test_nvumd_escapes.c include/osvgpu/nvumd_escape.h include/osvgpu/nvumd_geometry.h tests/nvumd_geometry_fixture.h mk/tests/nvumd-escapes.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Itests -o "$@" "$<"

$(BUILD)/test_nvumd_escapes.exe: tests/test_nvumd_escapes.c include/osvgpu/nvumd_escape.h include/osvgpu/nvumd_geometry.h include/osvgpu/umd_protocol.h Makefile mk/tests/nvumd-escapes.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -idirafter "$(SDK_SHARED)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -lgdi32
