# Link the per-case LeakSanitizer hook in ctest.h.
CTEST_LSAN_FLAGS := -fsanitize=leak -no-pie

.PHONY: test-c

test-c:
	@printf 'SUITES %s\n' '$(words $(C_HOST_TEST_CASES))'
	@status=0; $(foreach case,$(C_HOST_TEST_CASES),$(host-test-$(case)) || status=1;) exit $$status
