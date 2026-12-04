# Link the per-case LeakSanitizer hook in ctest.h.
CTEST_LSAN_FLAGS := -fsanitize=leak

CTEST_OBJECT := $(BUILD)/host/ctest.o

$(CTEST_OBJECT): tests/host/ctest.c tests/host/ctest.h
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -c -o "$@" $<

.PHONY: test-c

test-c:
	@printf 'SUITES %s\n' '$(words $(C_HOST_TEST_CASES))'
	@status=0; $(foreach case,$(C_HOST_TEST_CASES),$(host-test-$(case)) || status=1;) exit $$status
