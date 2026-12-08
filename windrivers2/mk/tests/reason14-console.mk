$(BUILD)/test_reason14_console.exe: tests/test_reason14_console.c tests/desktop_acquisition.h Makefile mk/tests/reason14-console.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -lsetupapi -lcfgmgr32
