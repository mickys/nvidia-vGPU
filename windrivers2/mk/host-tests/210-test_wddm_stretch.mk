HOST_TEST_CASES += test_wddm_stretch
define host-test-test_wddm_stretch
$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
  -fno-sanitize-recover=undefined tests/test_wddm_stretch.c -o $(BUILD)/test_wddm_stretch
$(BUILD)/test_wddm_stretch
endef
