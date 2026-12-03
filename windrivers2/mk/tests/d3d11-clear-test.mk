$(BUILD)/osvgpu-d3d11-clear-test.exe: src/um/osvgpu_d3d11_clear_test.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-clear-test.mk
	@mkdir -p "$(@D)"
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -Wl,--no-insert-timestamp -Itests -o "$@" "$<" \
	  "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler

# Wine is used only for the CLI protocol and the harness's pre-graphics
# reference refusal. Use a private prefix and specify WINDOWS_TEST_RUNNER.
pt24_probe_exes := $(addprefix $(BUILD)/,osvgpu-d3d11-clear-test.exe test_d3d11_srgb_border.exe test_d3d11_srgb_precision.exe test_d3d11_format_upload.exe test_d3d11_byte_textures.exe)

.PHONY: test-d3d11-probe-cli
test-d3d11-probe-cli: $(pt24_probe_exes)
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
	for exe in $(pt24_probe_exes); do \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments --reference warp --reference basic-render; \
		case "$$exe" in \
			*osvgpu-d3d11-clear-test.exe) \
				check 'device creation' --mrt-word-budget --reference warp; \
				check 'device creation' --reference warp --mrt-word-budget; \
				check 'device creation' --mrt-word-budget --warp; \
				check arguments --mrt-word-budget --draw; \
				check arguments --mrt-word-budget --mrt-word-budget ;; \
			*test_d3d11_srgb_border.exe) \
				check arguments --reference warp ;; \
			*test_d3d11_srgb_precision.exe) \
				check arguments --roundtrip --roundtrip; \
				check arguments --roundtrip --reference warp ;; \
			*test_d3d11_format_upload.exe) \
				check 'device creation' --warp; \
				check 'device creation' --reference basic-render; \
				check arguments --warp --reference warp ;; \
			*test_d3d11_byte_textures.exe) \
				check 'device creation' --mips --reference warp; \
				check 'device creation' --array-usage --warp; \
				check arguments --filter --reference warp; \
				check arguments --mips --array-usage ;; \
			*) exit 1 ;; \
		esac; \
		printf 'PASS: %s CLI and setup\n' "$$exe"; \
	done
