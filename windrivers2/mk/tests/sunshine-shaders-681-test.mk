$(BUILD)/sunshine_shaders_681.exe: tests/sunshine_shaders_681.cpp tests/sunshine_shaders_681_dxbc.inc Makefile mk/tests/sunshine-shaders-681-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" $< -ld3d11 -ldxgi
