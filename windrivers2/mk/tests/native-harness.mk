# The test-only archive uses the Windows C compiler from the project Makefile.
native_harness_dir := tests/native_harness
native_harness_flags := -std=c11 -O2 -Wall -Wextra -Werror
native_harness_objects := $(addprefix $(BUILD)/,native-harness-core.o native-harness-d3d.o)

$(BUILD)/native-harness-core.o: $(native_harness_dir)/harness.c $(native_harness_dir)/harness.h Makefile mk/tests/native-harness.mk
	@mkdir -p "$(@D)"
	$(WINCC) $(native_harness_flags) -c "$<" -o "$@"

$(BUILD)/native-harness-d3d.o: $(native_harness_dir)/d3d.c $(native_harness_dir)/d3d.h $(native_harness_dir)/harness.h Makefile mk/tests/native-harness.mk
	@mkdir -p "$(@D)"
	$(WINCC) $(native_harness_flags) -c "$<" -o "$@"

$(BUILD)/libnative-harness.a: $(native_harness_objects) Makefile mk/tests/native-harness.mk
	$(WINAR) rcs "$@" $(native_harness_objects)

$(BUILD)/test_d3d12_device_harness.exe: tests/test_d3d12_device_harness.cpp $(BUILD)/libnative-harness.a Makefile mk/tests/native-harness.mk
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o "$@" $(filter %.cpp %.a,$^) -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid
