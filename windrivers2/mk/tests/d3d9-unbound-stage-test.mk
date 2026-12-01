.PHONY: d3d9-unbound-stage-test
d3d9-unbound-stage-test: $(BUILD)/test_d3d9_unbound_stage.exe

$(BUILD)/test_d3d9_unbound_stage.exe: tests/test_d3d9_unbound_stage.cpp Makefile mk/tests/d3d9-unbound-stage-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9
