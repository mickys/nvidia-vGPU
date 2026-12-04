$(BUILD)/osvgpu-d3d11-clear-test.exe: src/um/osvgpu_d3d11_clear_test.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-clear-test.mk
	@mkdir -p "$(@D)"
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -Wl,--no-insert-timestamp -Itests -o "$@" "$<" \
	  "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler

# Wine is used only for the CLI protocol and the harness's pre-graphics
# reference refusal. Use a private prefix and specify WINDOWS_TEST_RUNNER.
pt24_probe_exes := $(addprefix $(BUILD)/,osvgpu-d3d11-clear-test.exe test_d3d11_srgb_border.exe test_d3d11_srgb_precision.exe test_d3d11_format_upload.exe test_d3d11_byte_textures.exe \
    test_d3d11_array_sample.exe test_d3d11_bc1_srgb_slots.exe test_d3d11_bc_mips.exe test_d3d11_byte_targets.exe test_d3d11_fp16_hdr.exe test_d3d11_texarray_read.exe test_d3d11_vertex_formats.exe \
    test_d3d11_aperture_pressure.exe test_d3d11_device_cycle.exe test_d3d11_dynamic_buffers.exe test_d3d11_large_upload.exe \
    test_d3d11_mip_upload.exe test_d3d11_one_row_pitch.exe test_d3d11_opened_surfaces.exe test_d3d11_rgba32f_staging.exe \
    test_d3d11_shared_cost.exe test_d3d11_short_update.exe test_d3d11_unorm_clear.exe test_d3d11_upload_cost.exe)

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
				check arguments --warp --reference warp; \
				check arguments --reference basic-render --warp; \
				check arguments --warp --warp; \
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
				check arguments --warp --reference warp; \
				check arguments --reference basic-render --warp; \
				check arguments --warp --warp; \
				check 'device creation' --mips --reference warp; \
				check 'device creation' --array-usage --warp; \
				check arguments --filter --reference warp; \
				check arguments --mips --array-usage ;; \
			*test_d3d11_array_sample.exe) \
				check 'device creation' --deferred --reference warp; \
				check arguments --deferred --deferred ;; \
			*test_d3d11_bc_mips.exe) \
				check 'device creation' --warp-only; \
				check arguments --warp-only --reference warp; \
				check arguments --decode; \
				check arguments --decode --warp-only; \
				check arguments --decode readings.txt --reference warp ;; \
			*test_d3d11_byte_targets.exe) \
				check 'device creation' --reference warp; \
				check arguments --mrt-d2d --d2d-replay; \
				check arguments --d2d-replay --reference warp ;; \
			*test_d3d11_fp16_hdr.exe) \
				check 'device creation' warp; \
				check arguments hardware --reference warp; \
				check arguments wine-software ;; \
			*test_d3d11_bc1_srgb_slots.exe|*test_d3d11_texarray_read.exe|*test_d3d11_vertex_formats.exe) \
				check 'device creation' --reference warp; \
				check 'device creation' --reference basic-render ;; \
			*test_d3d11_aperture_pressure.exe) \
				check arguments --mb; \
				check arguments --mb -1; \
				check arguments --chunk-mb 257; \
				check arguments --warp --reference warp; \
				check 'device creation' --warp; \
				check 'device creation' --reference basic-render ;; \
			*test_d3d11_device_cycle.exe) \
				check arguments 19; \
				check arguments 20x; \
				check 'device creation' 20 --reference warp ;; \
			*test_d3d11_dynamic_buffers.exe) \
				check arguments --draws 0; \
				check arguments --frames --reference warp; \
				check arguments --warp --warp; \
				check 'device creation' --warp ;; \
			*test_d3d11_large_upload.exe) \
				check arguments --warp --reference warp; \
				check 'device creation' --warp --require-no-wait ;; \
			*test_d3d11_mip_upload.exe) \
				check arguments --level-zero warp; \
				check arguments --level-zero warp out --reference warp; \
				check arguments --level-zero-self-test --reference warp; \
				check arguments --bgrx --bgrx; \
				check 'device creation' --level-zero warp out; \
				check 'device creation' --bgrx --reference basic-render ;; \
			*test_d3d11_one_row_pitch.exe) \
				check arguments --d3d10 --d3d10; \
				check arguments --reference basic-render --warp; \
				check 'device creation' --d3d10 --warp; \
				check 'device creation' --reference warp ;; \
			*test_d3d11_opened_surfaces.exe) \
				check arguments; \
				check arguments primary shared; \
				check 'device creation' shared --reference warp ;; \
			*test_d3d11_rgba32f_staging.exe) \
				check 'device creation' --reference warp; \
				check 'device creation' --reference basic-render ;; \
			*test_d3d11_shared_cost.exe) \
				check arguments legacy 17 9; \
				check arguments keyed 17x 9 2; \
				check 'device creation' nt 17 9 2 --reference warp ;; \
			*test_d3d11_short_update.exe) \
				check 'device creation' --reference warp; \
				check 'device creation' --reference basic-render ;; \
			*test_d3d11_unorm_clear.exe) \
				check arguments --self-test --self-test; \
				check arguments --self-test --reference warp; \
				check 'device creation' --reference warp ;; \
			*test_d3d11_upload_cost.exe) \
				check arguments --rounds 0; \
				check arguments --opened --opened-nt; \
				check arguments --open-handle -1; \
				check arguments --warp --reference warp; \
				check 'device creation' --share-matrix --warp; \
				check 'device creation' --cross-process --reference basic-render ;; \
			*) exit 1 ;; \
		esac; \
		printf 'PASS: %s CLI and setup\n' "$$exe"; \
	done
