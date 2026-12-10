pt24_vulkan_exes := $(addprefix $(BUILD)/test_vulkan_,calibrated_timestamps.exe \
    catalog_sweep.exe compute_sync_native.exe core_basics.exe debug_marker.exe \
    depth_clear_native.exe limit_values_native.exe msaa_resolve_native.exe \
    push_constants_native.exe timestamp.exe synchronization2.exe \
    depth_clip_control.exe depth_clip_enable.exe index_type_uint8.exe list_restart.exe \
    raster_state.exe output_state.exe native_subpass.exe fragment_restriction.exe \
    dynamic_state.exe large_framebuffer.exe linear_formats.exe)

$(pt24_vulkan_exes): tests/vulkan_native_probe.hpp tests/native_harness/harness.h $(BUILD)/libnative-harness.a

# The core offline check loads the ICD directly, with no Vulkan loader or device.
ifneq ($(strip $(SUNSHINE_COMPILER_RUNTIME_DIR)),)
$(BUILD)/libwinpthread-1.dll: $(SUNSHINE_COMPILER_RUNTIME_DIR)/libwinpthread-1.dll
	@mkdir -p "$(@D)"
	cp "$<" "$@"
else
$(BUILD)/libwinpthread-1.dll:
	@mkdir -p "$(@D)"
	cp "$$($(WINCXX) -print-file-name=libwinpthread-1.dll)" "$@"
endif

.PHONY: test-vulkan-native-probe-cli
test-vulkan-native-probe-cli: $(pt24_vulkan_exes) $(BUILD)/osvgpu-vulkan-icd.dll $(BUILD)/libwinpthread-1.dll $(BUILD)/test_vulkan_linear_formats_fixture.exe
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
	for exe in $(pt24_vulkan_exes); do \
		case "$$exe" in \
			*catalog_sweep.exe) \
				check arguments loader.dll icd.dll --attachment-work --attachment-work; \
				check 'native Vulkan on Wine' missing-loader.dll missing-icd.dll --attachment-work ;; \
			*core_basics.exe) \
				check arguments native loader.dll icd.dll offline; \
				check 'native Vulkan on Wine' native missing-loader.dll missing-icd.dll discovery; \
				status=0; output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe" offline missing-icd.dll) || status=$$?; \
				output=$$(printf '%s' "$$output" | tr -d '\r'); \
				if [ "$$status" -ne 2 ] || ! printf '%s\n' "$$output" | grep -q '^cannot load the ICD: '; then \
					printf '%s [offline missing-icd.dll]: expected ICD load failure, got status %s and stdout:\n%s\n' \
						"$$exe" "$$status" "$$output" >&2; exit 1; \
				fi; \
				status=0; output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe" offline osvgpu-vulkan-icd.dll) || status=$$?; \
				output=$$(printf '%s' "$$output" | tr -d '\r'); \
				want=$$(printf 'summary commands=7 failures=0 result=pass\nRESULT vulkan checks PASS\nEXIT 0'); \
				if [ "$$status" -ne 0 ] || [ "$$(printf '%s\n' "$$output" | tail -n 3)" != "$$want" ]; then \
					printf '%s [offline]: expected status 0 and final lines:\n%s\ngot status %s and stdout:\n%s\n' \
						"$$exe" "$$want" "$$status" "$$output" >&2; exit 1; \
				fi; \
				printf '%s\n' "$$want" ;; \
			*debug_marker.exe) \
				check arguments loader.dll icd.dll loader icd; \
				check 'native Vulkan on Wine' installed missing-loader.dll ;; \
			*compute_sync_native.exe|*limit_values_native.exe|*msaa_resolve_native.exe|*push_constants_native.exe|*synchronization2.exe) \
				check arguments loader.dll --icd=a.dll --icd=b.dll; \
				check 'native Vulkan on Wine' missing-loader.dll --icd=missing-icd.dll ;; \
			*raster_state.exe) \
				check arguments raster loader.dll icd.dll other.dll; \
				check 'vulkan setup' raster missing-loader.dll; \
				check 'vulkan setup' raster missing-loader.dll missing-icd.dll ;; \
			*output_state.exe) \
				check arguments optimal-rgba8 loader.dll; \
				check 'vulkan setup' output missing-loader.dll; \
				check 'vulkan setup' output missing-loader.dll missing-icd.dll ;; \
			*fragment_restriction.exe) \
				check arguments --require-graphics loader.dll --require-graphics; \
				check arguments loader.dll --only=boxes --only=static; \
				check 'vulkan setup' --require-graphics missing-loader.dll; \
				check 'vulkan setup' missing-loader.dll missing-icd.dll --require-graphics ;; \
			*dynamic_state.exe) \
				check arguments loader.dll --attachment-work --attachment-work; \
				check 'vulkan setup' missing-loader.dll --attachment-work; \
				check 'vulkan setup' missing-loader.dll missing-icd.dll --attachment-work ;; \
			*large_framebuffer.exe) \
				check arguments loader.dll --only=full --only=bounds; \
				check 'vulkan setup' missing-loader.dll --icd=missing-icd.dll ;; \
			*native_subpass.exe) \
				check arguments loader.dll --unknown; \
				check 'vulkan setup' missing-loader.dll; \
				check 'vulkan setup' missing-loader.dll missing-icd.dll ;; \
			*depth_clip_control.exe|*depth_clip_enable.exe|*index_type_uint8.exe|*list_restart.exe) \
				check arguments loader.dll --unknown; \
				check 'vulkan setup' missing-loader.dll ;; \
			*calibrated_timestamps.exe) \
				check arguments loader.dll --only=unknown --only=unknown; \
				check 'vulkan setup' missing-loader.dll; \
				check 'native Vulkan on Wine' kernel32.dll ;; \
			*linear_formats.exe) \
				check arguments missing-loader.dll osvgpu-vulkan-icd.dll unknown; \
				for mode in loader direct; do \
					set -- missing-loader.dll osvgpu-vulkan-icd.dll released; \
					marker='FATAL \[setup\] line [0-9][0-9]*: loader'; \
					if [ "$$mode" = direct ]; then \
						set -- missing-loader.dll osvgpu-vulkan-icd.dll fixed --icd-direct; \
						marker='mode=native icd-direct (no loader)'; \
					fi; \
					status=0; output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe" "$$@") || status=$$?; \
					output=$$(printf '%s' "$$output" | tr -d '\r'); \
					want=$$(printf 'RESULT vulkan linear formats FAIL\nEXIT 1'); \
					if [ "$$status" -ne 1 ] || \
						[ "$$(printf '%s\n' "$$output" | head -n 1)" != "profile=$$3" ] || \
						! printf '%s\n' "$$output" | grep -qx "$$marker" || \
						[ "$$(printf '%s\n' "$$output" | tail -n 2)" != "$$want" ]; then \
						printf '%s [%s]: unexpected status %s and stdout:\n%s\n' "$$exe" "$$*" "$$status" "$$output" >&2; \
						exit 1; \
					fi; \
				done; \
				fixture="$(BUILD)/test_vulkan_linear_formats_fixture.exe"; \
				output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$fixture" both); \
				printf '%s\n' "$$output" | tr -d '\r' | \
					diff -u ../tools/rounds/tests/fixtures/pt24/vulkan-linear-formats-fixture-both.txt -; \
				printf 'PASS %s both\n' "$$fixture" ;; \
			*depth_clear_native.exe|*timestamp.exe) \
				check arguments loader.dll --only=unknown --only=unknown; \
				check 'native Vulkan on Wine' missing-loader.dll ;; \
		esac; \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments --reference warp --reference basic-render; \
		printf 'PASS %s CLI\n' "$$exe"; \
	done

.PHONY: test-vulkan-host-image-copy-cli
test-vulkan-host-image-copy-cli: $(BUILD)/test_vulkan_host_image_copy.exe $(BUILD)/osvgpu-vulkan-icd.dll $(BUILD)/libwinpthread-1.dll
	@set -eu; \
	exe="$(BUILD)/test_vulkan_host_image_copy.exe"; \
	check() { \
		expected=$$1; result=$$2; fatal=$$3; shift 3; \
		status=0; output=$$(timeout 45s $(WINDOWS_TEST_RUNNER) "$$exe" "$$@") || status=$$?; \
		output=$$(printf '%s' "$$output" | tr -d '\r'); \
		tail=$$(printf '%s\n' "$$output" | tail -n 2); \
		want=$$(printf '%s\nEXIT %s' "$$result" "$$expected"); \
		if [ -n "$$fatal" ] && ! printf '%s\n' "$$output" | grep -Eq "^FATAL \\[setup\\] line [0-9]+: $$fatal$$"; then \
			printf '%s [%s]: missing %s load diagnostic\n%s\n' "$$exe" "$$*" "$$fatal" "$$output" >&2; exit 1; \
		fi; \
		if [ "$$status" -ne "$$expected" ] || [ "$$tail" != "$$want" ]; then \
			printf '%s [%s]: expected status %s and final lines:\n%s\ngot status %s and stdout:\n%s\n' \
				"$$exe" "$$*" "$$expected" "$$want" "$$status" "$$output" >&2; exit 1; \
		fi; \
	}; \
	check 2 'RESULT arguments FAIL' '' missing-loader.dll; \
	check 2 'RESULT arguments FAIL' '' missing-loader.dll missing-icd.dll unknown; \
	check 2 'RESULT arguments FAIL' '' missing-loader.dll missing-icd.dll fixed --unknown; \
	check 2 'RESULT arguments FAIL' '' missing-loader.dll missing-icd.dll fixed --icd-direct --icd-direct; \
	check 2 'RESULT arguments FAIL' '' missing-loader.dll missing-icd.dll fixed --reference warp; \
	check 1 'RESULT fail' icd missing-loader.dll missing-icd.dll fixed; \
	check 1 'RESULT fail' loader missing-loader.dll osvgpu-vulkan-icd.dll fixed; \
	check 2 'RESULT native Vulkan on Wine FAIL' '' missing-loader.dll osvgpu-vulkan-icd.dll fixed --icd-direct; \
	printf 'PASS Vulkan host-image copy CLI\n'

$(BUILD)/test_vulkan_native_probe_cli_host: tests/test_vulkan_native_probe_cli.cpp tests/vulkan_native_probe.hpp tests/native_harness/harness.c tests/native_harness/harness.h
	@mkdir -p "$(@D)"
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -c tests/native_harness/harness.c -o "$@.o"
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror "$<" "$@.o" -o "$@"

.PHONY: test-vulkan-native-probe-cli-host
test-vulkan-native-probe-cli-host: $(BUILD)/test_vulkan_native_probe_cli_host
	@set -eu; \
	check() { \
		expected=$$1; verdict=$$2; shift 2; \
		status=0; output=$$("$(BUILD)/test_vulkan_native_probe_cli_host" "$$@") || status=$$?; \
		want=$$(printf 'RESULT arguments %s\nEXIT %s' "$$verdict" "$$expected"); \
		if [ "$$status" -ne "$$expected" ] || [ "$$output" != "$$want" ]; then \
			printf '[%s]: expected status %s and stdout:\n%s\ngot status %s and stdout:\n%s\n' \
				"$$*" "$$expected" "$$want" "$$status" "$$output" >&2; exit 1; \
		fi; \
	}; \
	check 2 FAIL grouped loader.dll --icd=a.dll --icd=b.dll; \
	check 2 FAIL grouped loader.dll --reference warp --reference basic-render; \
	check 2 FAIL grouped loader.dll --reference warp; \
	check 2 FAIL grouped loader.dll --reference; \
	check 2 FAIL grouped loader.dll --only=unknown; \
	check 2 FAIL grouped loader.dll --only=limits --only=values; \
	check 2 FAIL grouped loader.dll --icd=; \
	check 2 FAIL core native loader.dll icd.dll offline; \
	check 2 FAIL core offline icd.dll discovery; \
	check 2 FAIL marker loader.dll icd.dll loader icd; \
	check 2 FAIL catalog loader.dll icd.dll --attachment-work --attachment-work; \
	check 0 PASS catalog loader.dll icd.dll --attachment-work; \
	check 0 PASS core native loader.dll icd.dll discovery; \
	check 0 PASS core offline icd.dll; \
	check 0 PASS marker installed loader.dll; \
	check 0 PASS marker loader.dll icd.dll loader; \
	check 0 PASS grouped loader.dll --only=limits --icd=selected.dll; \
	check 2 FAIL fragment --require-graphics loader.dll --require-graphics; \
	check 2 FAIL fragment loader.dll --only=boxes --only=static; \
	check 2 FAIL fragment --only=depth-bias-wire loader.dll; \
	check 2 FAIL fragment loader.dll icd.dll other.dll; \
	check 2 FAIL fragment --only=boxes; \
	check 0 PASS fragment --only=boxes loader.dll --require-graphics icd.dll; \
	check 2 FAIL optional loader.dll --attachment-work icd.dll; \
	check 2 FAIL optional loader.dll --attachment-work --attachment-work; \
	check 0 PASS optional loader.dll icd.dll --attachment-work; \
	check 2 FAIL large loader.dll --only=full --only=bounds; \
	check 2 FAIL large loader.dll --only=refusals; \
	check 0 PASS large loader.dll --icd=icd.dll --only=negative-height; \
	printf 'PASS Vulkan native shared CLI checks\n'
