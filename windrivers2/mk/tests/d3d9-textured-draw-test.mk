.PHONY: d3d9-textured-draw-test
d3d9-textured-draw-test: $(BUILD)/test_d3d9_textured_draw.exe

$(BUILD)/test_d3d9_textured_draw.exe: tests/test_d3d9_textured_draw.cpp tests/d3d9_reference.h Makefile mk/tests/d3d9-textured-draw-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9 -lversion -lbcrypt

.PHONY: d3d9-reference-test
d3d9-reference-test: $(BUILD)/test_d3d9_reference.exe

$(BUILD)/test_d3d9_reference.exe: tests/test_d3d9_reference.cpp tests/d3d9_reference.h Makefile mk/tests/d3d9-textured-draw-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -lversion -lbcrypt
