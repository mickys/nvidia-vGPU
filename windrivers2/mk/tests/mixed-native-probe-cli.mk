# Wine runs malformed arguments and pre-graphics reference refusals only.
pt24_mixed_exes := $(addprefix $(BUILD)/,probe29e.exe test_d3d10_present_cost.exe \
    test_d3d12_device.exe test_wddm_capture_native.exe test_wddm_d16_msaa_native.exe \
    test_wddm_virtual_native.exe test_wgl_resize_exit.exe)

.PHONY: test-mixed-native-probe-cli
test-mixed-native-probe-cli: $(pt24_mixed_exes)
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
	for exe in $(pt24_mixed_exes); do \
		case "$$exe" in \
			*probe29e.exe|*test_d3d12_device.exe) \
				check arguments --warp --reference warp ;; \
			*test_d3d10_present_cost.exe) \
				check arguments 64 64 1 depth default 1 --reference warp ;; \
			*test_wddm_capture_native.exe) \
				check arguments missing.dll --compile-only --compile-only ;; \
			*test_wddm_d16_msaa_native.exe) \
				check arguments a.dll b.dll c.dll d24s8 d24s8 ;; \
			*test_wddm_virtual_native.exe) \
				check arguments --copy --context-only ;; \
			*test_wgl_resize_exit.exe) \
				check arguments --generic --generic --display=D --adapter=A '--receipt=C:\unused.txt' ;; \
		esac; \
		check arguments --unknown; \
		check arguments --reference; \
		check arguments --reference wine; \
		check arguments --reference warp --reference basic-render; \
		case "$$exe" in \
			*probe29e.exe|*test_d3d12_device.exe) \
				check arguments --reference basic-render --warp; \
				check arguments --warp --warp; \
				check 'device creation' --warp; \
				check 'device creation' --reference warp; \
				check 'device creation' --reference basic-render; \
				case "$$exe" in *probe29e.exe) \
					check arguments --custom --custom; \
					check 'device creation' --custom --reference warp ;; \
				esac ;; \
			*test_d3d10_present_cost.exe) \
				check arguments 64x 64 1 depth default 1; \
				check arguments 64 64 1 depth 3 1; \
				check arguments 64 64 1 depth default 1 64 64 1 nodepth default 1 ;; \
			*test_wddm_capture_native.exe) \
				check arguments --compile-only; \
				check arguments missing.dll --reference basic-render ;; \
			*test_wddm_d16_msaa_native.exe) \
				check arguments a.dll b.dll c.dll --reference basic-render; \
				check arguments a.dll b.dll ;; \
			*test_wddm_virtual_native.exe) \
				check arguments --copy --copy; \
				check arguments --context-only --reference basic-render ;; \
			*test_wgl_resize_exit.exe) \
				check arguments --display=D --display=E --adapter=A '--receipt=C:\unused.txt'; \
				check arguments --generic --display=D --adapter=A '--receipt=C:\unused.txt' --reference basic-render; \
				check 'reference setup' --generic --display=D --adapter=A '--receipt=C:\unused.txt' ;; \
		esac; \
		printf 'PASS %s CLI\n' "$$exe"; \
	done
