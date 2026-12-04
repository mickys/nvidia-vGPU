.PHONY: test_sm5_texture_compiler test_texture_compiler_parity
test_sm5_texture_compiler test_texture_compiler_parity: %: $(BUILD)/c_% $(BUILD)/compiler-abi-probe.exe
	@test "$(origin WINDOWS_TEST_RUNNER)" = 'command line' && test -n "$(WINDOWS_TEST_RUNNER)" && \
	    test -n "$$WINEPREFIX" && test -n "$$TMPDIR" || \
	    { echo 'Set WINDOWS_TEST_RUNNER on the command line and export private WINEPREFIX and TMPDIR'; exit 2; }
	SHADER_ABI_PROBE="$(abspath $(BUILD)/compiler-abi-probe.exe)" "$<" --runner $(WINDOWS_TEST_RUNNER)
