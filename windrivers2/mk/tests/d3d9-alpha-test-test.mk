.PHONY: d3d9-alpha-test-test
d3d9-alpha-test-test: $(BUILD)/test_d3d9_alpha_test.exe

$(BUILD)/test_d3d9_alpha_test.exe: tests/test_d3d9_alpha_test.cpp Makefile mk/tests/d3d9-alpha-test-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9
