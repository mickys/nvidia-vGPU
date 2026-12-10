HOST_TEST_CASES += test_wddm_cursor
define host-test-test_wddm_cursor
$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
  -fno-sanitize-recover=undefined tests/test_wddm_cursor.c -o $(BUILD)/test_wddm_cursor
$(BUILD)/test_wddm_cursor
endef
