.PHONY: d3d11-default-sampler-test
d3d11-default-sampler-test: $(BUILD)/test_d3d11_default_sampler.exe

$(BUILD)/test_d3d11_default_sampler.exe: tests/test_d3d11_default_sampler.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-default-sampler-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47

.PHONY: d3d10-default-sampler-test
d3d10-default-sampler-test: $(BUILD)/test_d3d10_default_sampler.exe

$(BUILD)/test_d3d10_default_sampler.exe: tests/test_d3d10_default_sampler.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-default-sampler-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d10 -ldxgi -ld3dcompiler_47
