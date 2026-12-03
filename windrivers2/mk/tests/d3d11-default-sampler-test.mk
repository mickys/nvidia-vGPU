.PHONY: d3d11-default-sampler-test
d3d11-default-sampler-test: $(BUILD)/test_d3d11_default_sampler.exe

$(BUILD)/test_d3d11_default_sampler.exe: tests/test_d3d11_default_sampler.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-default-sampler-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47

.PHONY: d3d10-default-sampler-test
d3d10-default-sampler-test: $(BUILD)/test_d3d10_default_sampler.exe

$(BUILD)/test_d3d10_default_sampler.exe: tests/test_d3d10_default_sampler.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-default-sampler-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47

# Use a private Wine prefix. These checks finish before graphics work.
sampler_probe_exes := $(addprefix $(BUILD)/,test_d3d10_default_sampler.exe test_d3d11_default_sampler.exe)

.PHONY: test-default-sampler-cli
test-default-sampler-cli: $(sampler_probe_exes)
	@set -eu; \
	check() { \
		expected=$$1; shift; \
		status=0; output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe" "$$@") || status=$$?; \
		output=$$(printf '%s' "$$output" | tr -d '\r'); \
		want=$$(printf 'RESULT %s FAIL\nEXIT 2' "$$expected"); \
		if [ "$$status" -ne 2 ] || [ "$$output" != "$$want" ]; then \
			printf '%s [%s]: expected status 2 and stdout:\n%s\ngot status %s and stdout:\n%s\n' \
				"$$exe" "$$*" "$$want" "$$status" "$$output" >&2; exit 1; \
		fi; \
	}; \
	for exe in $(sampler_probe_exes); do \
		case "$$exe" in \
			*test_d3d10_default_sampler.exe) mode=--empty-slot; other=--border ;; \
			*test_d3d11_default_sampler.exe) mode=--border; other=--mirror-once ;; \
			*) exit 1 ;; \
		esac; \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments "$$mode" --unknown; \
		check arguments "$$mode" "$$mode"; \
		check arguments "$$mode" "$$other"; \
		check arguments --warp --warp; \
		check arguments --warp --reference warp; \
		check arguments --reference basic-render --warp; \
		check arguments --reference warp --reference basic-render; \
		if [ "$$mode" = --border ]; then \
			check arguments --border-compare --reference warp; \
			check arguments --dropped-draw --warp; \
		fi; \
		check 'device creation' "$$mode" --warp; \
		check 'device creation' "$$mode" --reference warp; \
		check 'device creation' --reference warp "$$mode"; \
		check 'device creation' "$$mode" --reference basic-render; \
		printf 'PASS: %s CLI and setup\n' "$$exe"; \
	done
