.PHONY: d3d9-untransformed-test
d3d9-untransformed-test: $(BUILD)/test_d3d9_untransformed.exe

$(BUILD)/test_d3d9_untransformed.exe: tests/test_d3d9_untransformed.cpp Makefile mk/tests/d3d9-untransformed-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9
