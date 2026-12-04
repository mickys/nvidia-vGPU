# Use Wine only for argument handling, reference refusal and the CPU-only
# fixture-format checks. WINDOWS_TEST_RUNNER must use a private WINEPREFIX.
pt24_d3d9_exes := $(addprefix $(BUILD)/,test_d3d9_alpha_test.exe test_d3d9_app_calls.exe \
    test_d3d9_max_mip_level.exe test_d3d9_reference.exe test_d3d9_surface_ops.exe \
    test_d3d9_textured_draw.exe test_d3d9_unbound_stage.exe test_d3d9_untransformed.exe \
    test_d3d9_window_ops.exe)

.PHONY: test-d3d9-probe-cli
test-d3d9-probe-cli: $(pt24_d3d9_exes)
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
	for exe in $(pt24_d3d9_exes); do \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments --reference warp --reference basic-render; \
		case "$$exe" in \
			*test_d3d9_reference.exe) \
				check arguments --reference warp; \
				check arguments --reference basic-render; \
				output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe"); \
				last=$$(printf '%s\n' "$$output" | tr -d '\r' | tail -n 2); \
				want=$$(printf 'RESULT reference format PASS\nEXIT 0'); \
				if [ "$$last" != "$$want" ]; then printf '%s\n' "$$output" >&2; exit 1; fi ;; \
			*test_d3d9_app_calls.exe) \
				check arguments not-a-group --reference basic-render; \
				check arguments queries validate; \
				check arguments queries --warp-reference --reference basic-render; \
				check arguments --reference warp queries --warp-reference; \
				check arguments queries --warp-reference --warp-reference; \
				check 'device creation' queries --warp-reference; \
				check 'device creation' --reference warp queries; \
				check 'device creation' queries --reference basic-render ;; \
			*test_d3d9_alpha_test.exe|*test_d3d9_untransformed.exe|*test_d3d9_surface_ops.exe) \
				check arguments --warp-reference --reference basic-render; \
				check arguments --reference warp --warp-reference; \
				check arguments --warp-reference --warp-reference; \
				check 'device creation' --warp-reference; \
				check 'device creation' --reference warp; \
				check 'device creation' --reference basic-render; \
				case "$$exe" in *test_d3d9_surface_ops.exe) \
					check arguments --convert --convert; \
					check 'device creation' --convert --reference basic-render ;; \
				esac ;; \
			*test_d3d9_max_mip_level.exe) \
				check arguments --adapter0 --warp-on12; \
				check arguments --adapter0 --adapter0; \
				check arguments --warp-on12 --warp-on12; \
				check arguments --warp-on12 --reference warp; \
				check arguments --reference basic-render --adapter0; \
				check arguments --setlod-only --point-mip-only; \
				check arguments --mip-filter-only --mip-filter-only; \
				check 'device creation' --adapter0 --setlod-only; \
				check 'device creation' --point-mip-only --warp-on12; \
				check 'device creation' --reference basic-render; \
				check 'device creation' --reference warp ;; \
			*test_d3d9_textured_draw.exe) \
				check arguments --dynamic-narrow --dynamic-dxt; \
				check arguments --dynamic-dxt --dynamic-dxt; \
				check arguments --dynamic-dxt --capture-reference; \
				check arguments --capture-reference capture.bin; \
				check arguments --dynamic-dxt --capture-reference capture.bin --compare-reference compare.bin; \
				check arguments --dynamic-dxt --compare-reference compare.bin --reference basic-render; \
				check arguments --dynamic-dxt --capture-reference capture.bin --reference warp; \
				check arguments --reference basic-render --dynamic-dxt --capture-reference capture.bin; \
				check 'device creation' --dynamic-dxt --capture-reference capture.bin; \
				check 'device creation' --dynamic-dxt --reference basic-render; \
				check 'device creation' --reference warp ;; \
			*test_d3d9_window_ops.exe) \
				check arguments unknown-step --reference basic-render; \
				check arguments present-stats draw; \
				check arguments draw --capture-reference capture.bin; \
				check arguments present-stats --capture-reference capture.bin --compare-reference compare.bin; \
				check arguments --reference basic-render present-stats --capture-reference capture.bin; \
				check arguments present-stats --compare-reference compare.bin --reference warp; \
				check 'device creation' present-stats --capture-reference capture.bin; \
				check 'device creation' present-stats --reference basic-render; \
				check 'device creation' --reference warp present-stats ;; \
			*) \
				check 'device creation' --reference basic-render; \
				check 'device creation' --reference warp ;; \
		esac; \
		printf 'PASS %s CLI\n' "$$exe"; \
	done
