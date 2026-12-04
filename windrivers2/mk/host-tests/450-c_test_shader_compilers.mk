# The compiler suites use externally provisioned shader toolchains and
# reference outputs. Keep the unprovisioned host gate independent of them.
SHADER_HOST_SUITES := test_shader_frontend test_compiler_bridge test_shader_capture_replay
SHADER_WINDOWS_SUITES := test_sm5_texture_compiler test_texture_compiler_parity
shader-test-binaries = $(addprefix $(BUILD)/c_,$(1))

$(call shader-test-binaries,$(SHADER_HOST_SUITES) $(SHADER_WINDOWS_SUITES)): $(BUILD)/c_%: \
    tests/host/%.c tests/host/ctest.h tests/host/shader-compiler-test.h \
    tests/host/shader-bridge-test.h tests/host/shader-windows-test.h \
    include/osvgpu/compiler.h include/osvgpu/shader.h src/shader.c $(CTEST_OBJECT)
	$(CC) $(CFLAGS) -D_GNU_SOURCE $(CTEST_LSAN_FLAGS) -o "$@" $< src/shader.c $(CTEST_OBJECT) -ldl

.PHONY: $(SHADER_HOST_SUITES)
$(SHADER_HOST_SUITES): %: $(BUILD)/c_%
	"$<"

# Opt in to the provisioned host suites without changing the default host plan.
ifeq ($(SHADER_COMPILER_HOST_TESTS),1)
test test-c: $(call shader-test-binaries,$(SHADER_HOST_SUITES))
HOST_TEST_CASES += $(addprefix c_,$(SHADER_HOST_SUITES))
C_HOST_TEST_CASES += $(addprefix c_,$(SHADER_HOST_SUITES))
$(foreach suite,$(SHADER_HOST_SUITES),$(eval host-test-c_$(suite) = "$(BUILD)/c_$(suite)"))
endif
