$(BUILD)/swapchain_661.exe: tests/swap661/swap.cpp mk/tests/swapchain-661.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ld3d12 -ldxgi -ldxguid -ldwmapi
