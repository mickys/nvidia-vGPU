# The runner must be Wine with a private prefix. The harness rejects Wine
# before attempting to open a Microsoft reference device.
picture_probe_exes := $(addprefix $(BUILD)/,test_d3d11_bgra_vertex.exe test_d3d11_cube_readback.exe)

.PHONY: test-d3d11-picture-probe-cli
test-d3d11-picture-probe-cli: $(picture_probe_exes)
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
	for exe in $(picture_probe_exes); do \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments --reference warp --unknown; \
		check arguments --reference warp --reference basic-render; \
		check arguments --warp-only --warp-only; \
		check arguments --warp-only --reference warp; \
		check arguments --reference basic-render --warp-only; \
		check 'device creation'; \
		check 'device creation' --warp-only; \
		check 'device creation' --reference warp; \
		check 'device creation' --reference basic-render; \
		printf 'PASS: %s CLI and setup\n' "$$exe"; \
	done
