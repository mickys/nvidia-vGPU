$(BUILD)/vidmem_budget_636.exe: tests/vidmem_budget_636.c include/osvgpu/umd_protocol.h
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -idirafter "$(SDK_SHARED)" -o "$@" "$<" -lgdi32
