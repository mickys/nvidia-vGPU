.PHONY: d3d9-app-calls-test
d3d9-app-calls-test: $(BUILD)/test_d3d9_app_calls.exe

$(BUILD)/test_d3d9_app_calls.exe: tests/test_d3d9_app_calls.cpp Makefile mk/tests/d3d9-app-calls-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9
