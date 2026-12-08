$(BUILD)/test_system_sampler.exe: tests/test_system_sampler.c tests/desktop_acquisition.h Makefile mk/tests/system-sampler.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -lpdh -municode
