# Focused, opt-in WGL resize probe; build only, with no guest or display changes.
$(BUILD)/test_wgl_resize_exit.exe: tests/test_wgl_resize_exit.c $(BUILD)/libnative-harness.a
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a -lopengl32 -lgdi32
