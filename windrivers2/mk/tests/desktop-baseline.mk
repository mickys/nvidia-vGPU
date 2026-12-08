$(BUILD)/test_desktop_baseline.exe: tests/test_desktop_baseline.c tests/desktop_acquisition.h Makefile mk/tests/desktop-baseline.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ldwmapi -luser32 -municode
