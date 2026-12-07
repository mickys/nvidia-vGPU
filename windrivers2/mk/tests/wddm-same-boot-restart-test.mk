$(BUILD)/test_wddm_same_boot_restart.exe: tests/test_wddm_same_boot_restart.c Makefile mk/tests/wddm-same-boot-restart-test.mk
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -Wl,--no-insert-timestamp -o $@ $< -lsetupapi -lcfgmgr32 -luuid -lgdi32 -ladvapi32
