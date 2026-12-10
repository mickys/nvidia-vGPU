CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -Iinclude
BUILD := build

OSVGPU_PACKAGE_DIR ?= out/osvgpu-wddm

# Fault injection is available only to the explicit signing trial target.
OSVGPU_TRIAL_IDLE_FAULTS ?= 0
ifneq ($(OSVGPU_TRIAL_IDLE_FAULTS),0)
ifneq ($(OSVGPU_TRIAL_IDLE_FAULTS),1)
$(error OSVGPU_TRIAL_IDLE_FAULTS must be 0 or 1)
endif
ifneq ($(MAKECMDGOALS),wddm-trial-package)
$(error OSVGPU_TRIAL_IDLE_FAULTS requires only the wddm-trial-package goal)
endif
endif

# Make splits target paths on whitespace, and package recipes use shell paths.
# Validate before Make parses BUILD targets or runs any trial prerequisites.
ifneq ($(filter wddm-trial-package,$(MAKECMDGOALS)),)
trial_path_invalid_bytes = $(shell printf '%s' '$(subst ','"'"',$(1))' | LC_ALL=C tr -d 'a-zA-Z0-9_./-' | wc -c)
$(foreach path,BUILD OSVGPU_PACKAGE_DIR,$(if $(and $($(path)),$(filter 0,$(call trial_path_invalid_bytes,$($(path))))),,$(error $(path) must be a nonempty path using only letters, digits, underscore, dot, slash or hyphen for wddm-trial-package (no whitespace))))
endif
DRAW_INTERNAL_HEADERS := include/osvgpu/draw_batch.h src/osvgpu_rgba8_4x_resolve.h src/osvgpu_rgba8_4x_resolve_sm89.inc src/osvgpu_tessellation_draw.h src/compiler/osvgpu_tessellation.h include/osvgpu/compiler.h

.PHONY: native-etw-collector test test-umd test-gl-selection test-gl-client-array-types win wddm-check wddm wddm-package wddm-release wgl-extension-package verify-package-certs wddm-status wddm-umd-probe clean FORCE

FORCE:

test: test-wgl-context-attributes
	$(foreach case,$(HOST_TEST_CASES),$(host-test-$(case))$(host-test-newline))


.PHONY: test-wgl-context-attributes
test-wgl-context-attributes: $(BUILD)/test_wgl_context_attributes
	"$<"

$(BUILD)/test_wgl_context_attributes: tests/test_wgl_context_attributes.c src/um/osvgpu_wgl_context.h
	mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -o "$@" "$<"

define host-test-newline


endef

# The screen stream's colour pass, interpreted and compared with the NVENC
# client's CPU conversion.
$(BUILD)/test_capture_program: tests/test_capture_program.c src/capture_program.c include/osvgpu/capture_program.h src/kmd/osvgpu_wddm_capture_native.inc src/kmd/osvgpu_wddm_capture_launch.inc include/osvgpu/wddm_compute_general.h include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/wddm_compute_launch.h include/osvgpu/compute_qmd.h include/osvgpu/spirv_compute.h include/osvgpu/escape.h src/um/nvenc/osvgpu_nvenc_blocklinear.c tests/compat/blocklinear.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Iinclude -Itests/compat -o $@ tests/test_capture_program.c src/capture_program.c src/um/nvenc/osvgpu_nvenc_blocklinear.c

$(BUILD)/test_wddm_program_callbacks: tests/test_wddm_program_callbacks.c src/kmd/osvgpu_wddm_program.inc src/shader.c include/osvgpu/program_upload.h include/osvgpu/shader.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_wddm_program_callbacks.c src/shader.c

# Override with a different Wine loader or a native Windows runner.
WINDOWS_TEST_RUNNER ?= wine
.PHONY: test-umd-so
test-umd-so: $(BUILD)/test_umd_draw.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_umd_draw.exe --stream-output

test-umd: $(BUILD)/test_umd_draw.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_umd_draw.exe

test-gl-selection: $(BUILD)/test_gl_selection.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_selection.exe

test-gl-client-array-types: $(BUILD)/test_gl_client_array_types.exe $(BUILD)/test_gl_client_array_pixels.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_client_array_types.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_client_array_pixels.exe

GL_ICD_HEADERS := src/um/osvgpu_wgl_context.h src/um/osvgpu_gl_icd_abi.h src/um/osvgpu_gl_core.inc \
  src/um/osvgpu_gl_framebuffer.inc src/um/osvgpu_gl_shader.inc src/um/osvgpu_gl_core_api.inc \
  src/um/osvgpu_gl_native.inc src/um/osvgpu_gl_images.inc src/um/osvgpu_gl_queries.inc \
  src/um/osvgpu_gl_reflection.inc src/um/osvgpu_wgl_dx_interop.inc \
  src/um/osvgpu_gl_compute.h src/um/osvgpu_gl_compute.inc src/um/osvgpu_gl_debug.inc

$(BUILD)/test_gl_client_array_pixels.exe: tests/test_gl_client_array_pixels.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32

$(BUILD)/test_gl_client_array_types.exe: tests/test_gl_client_array_types.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32

$(BUILD)/test_gl_selection.exe: tests/test_gl_selection.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

$(BUILD)/test_video_layout: tests/test_video_layout.c tests/video_processor_pixels.inc include/osvgpu/video_blit.h include/osvgpu/video_layout.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $<

$(BUILD)/test_mip_layout: tests/test_mip_layout.c include/osvgpu/mip_layout.h include/osvgpu/escape.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $<

$(BUILD)/test_wire: src/wire.c tests/test_wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/wire.c tests/test_wire.c

# The same checks with the screen capture channel's handles taken (card #324).
$(BUILD)/test_wire_capture: src/wire.c tests/test_wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DOSVGPU_INTERNAL_SCREEN_CAPTURE=1 -o $@ src/wire.c tests/test_wire.c

$(BUILD)/test_twod_bytes: src/wire.c tests/test_twod_bytes.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/wire.c tests/test_twod_bytes.c

$(BUILD)/test_draw: include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h src/draw.c src/wire.c tests/test_draw.c include/osvgpu/shader.h include/osvgpu/draw.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/spirv_compute.h include/osvgpu/compiler.h $(DRAW_INTERNAL_HEADERS) $(BUILD)/host-test-switch.config
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HOST_TEST_SWITCH) -o $@ src/draw.c src/wire.c tests/test_draw.c

# The batch validator is compiled in for its test whatever the switch says.
D9_PACK_PROGRAMS := d9_pack_alpha.exe d9_pack_caps.exe d9_pack_clear.exe d9_pack_depth.exe d9_pack_indexed.exe d9_pack_rtt.exe d9_pack_shader.exe d9_pack_texture.exe d9_pack_triangle.exe d9_pack_upload.exe

$(addprefix $(BUILD)/,$(D9_PACK_PROGRAMS)): $(BUILD)/%.exe: tests/%.cpp tests/d9_pack.hpp $(BUILD)/libnative-harness.a
	@mkdir -p $(@D)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47

$(BUILD)/test_d3d9_combiner: tests/test_d3d9_combiner.c src/um/osvgpu_d3d9_combiner.h
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $< -lm

$(BUILD)/test_draw_batch: src/draw.c src/wire.c tests/test_draw_batch.c include/osvgpu/draw.h include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) $(BUILD)/host-test-switch.config
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HOST_TEST_SWITCH) -DOSVGPU_INTERNAL_DRAW_BATCH=1 -o $@ src/draw.c src/wire.c tests/test_draw_batch.c

# BGRA8 4x colour targets exist only with the 4x qualification switch.
$(BUILD)/test_draw_bgra8_4x: src/draw.c src/wire.c tests/test_draw_bgra8_4x.c include/osvgpu/draw.h include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) $(BUILD)/host-test-switch.config
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HOST_TEST_SWITCH) -DOSVGPU_INTERNAL_RGBA8_4X=1 -o $@ src/draw.c src/wire.c tests/test_draw_bgra8_4x.c

$(BUILD)/test_shader: src/shader.c tests/test_shader.c include/osvgpu/shader.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/shader.c tests/test_shader.c

$(BUILD)/test_ioctl_access: tests/test_ioctl_access.c include/osvgpu/ioctl.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_ioctl_access.c

WINCC := x86_64-w64-mingw32-gcc
WINAR ?= x86_64-w64-mingw32-ar
# Opt-in host build. Keep the binary and compiler temporaries in one run directory.
native-etw-collector:
	@set -eu; \
	case "$(NATIVE_ETW_RUN_DIR)" in /*) ;; *) echo "Set absolute NATIVE_ETW_RUN_DIR" >&2; exit 2;; esac; \
	case "$(NATIVE_ETW_OUTPUT)" in /*) ;; *) echo "Set absolute NATIVE_ETW_OUTPUT" >&2; exit 2;; esac; \
	run_dir=$$(realpath -e -- "$(NATIVE_ETW_RUN_DIR)"); \
	case "$$run_dir" in /root/.t3/worktrees/vgpu-drivers/tmp/runs/*) ;; *) echo "Run directory must be under workspace tmp/runs" >&2; exit 2;; esac; \
	output=$$(realpath -m -- "$(NATIVE_ETW_OUTPUT)"); \
	case "$$output" in "$$run_dir"/*) ;; *) echo "Output must be inside NATIVE_ETW_RUN_DIR" >&2; exit 2;; esac; \
	test -d "$$(dirname -- "$$output")" || { echo "Output directory does not exist" >&2; exit 2; }; \
	for temp_dir in "$(TMPDIR)" "$(TMP)" "$(TEMP)"; do \
		case "$$temp_dir" in /*) ;; *) echo "Set absolute TMPDIR, TMP, and TEMP" >&2; exit 2;; esac; \
		resolved=$$(realpath -e -- "$$temp_dir"); \
		case "$$resolved" in "$$run_dir"|"$$run_dir"/*) ;; *) echo "Temp paths must be inside NATIVE_ETW_RUN_DIR" >&2; exit 2;; esac; \
	done; \
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -o "$$output" tools/native-collector.c -ladvapi32 -lwevtapi -lole32 -lbcrypt

WINCXX := x86_64-w64-mingw32-g++
WINCFLAGS := -std=c11 -Wall -Wextra -Werror -Iinclude -I/usr/x86_64-w64-mingw32/include/ddk -ffreestanding -fno-stack-protector -fno-builtin -mno-stack-arg-probe

win: $(BUILD)/osvgpu.sys $(BUILD)/osvgpu-handshake.exe

# Compile the WDDM entry against official SDK/WDK headers without requiring
# MSVC's Windows linker. The resulting object is only an ABI/syntax check.
CLANG ?= clang
CLANGXX ?= clang++
SDK_SHARED ?=
SDK_UM ?=
WDK_UM ?=
WDK_SHARED ?=
WDK_KM ?=
WDK_KM_LIB ?=
LLD_LINK ?= lld-link
include mk/trial-switches.mk
trial-switch-fragments := $(sort $(wildcard mk/trial-switches/*.mk))
include $(trial-switch-fragments)
$(foreach fragment,$(trial-switch-fragments),$(if $(filter $(basename $(notdir $(fragment))),$(SYS_FEATURE_SWITCHES) $(UMD_FEATURE_SWITCHES)),,$(error $(fragment) must register its switch with override SYS_FEATURE_SWITCHES or override UMD_FEATURE_SWITCHES)))

WDDM_OUTPUTS := $(BUILD)/osvgpu-wddm.sys
ifeq ($(strip $(OSVGPU_KMD_SYMBOLS)),1)
WDDM_OUTPUTS += $(BUILD)/osvgpu-wddm.pdb
WDDM_DEBUG_CFLAGS := -g -gcodeview
# Keep unreferenced WDK metadata sections out of the symbol-enabled image.
WDDM_DEBUG_LINK := /debug:full /opt:ref /pdb:"$(BUILD)/osvgpu-wddm.pdb" /pdbaltpath:%_PDB%
endif

override feature_defines = $(foreach flag,$(1),-D$(flag)=$(strip $($(flag))))
override feature_values = $(foreach flag,$(1),$(call release_shell_quote,$(flag)=$(strip $($(flag)))))

WDDM_CFLAGS := -target x86_64-pc-windows-msvc -mcx16 -fms-extensions -D_AMD64_ -DAMD64 \
	$(call feature_defines,$(SYS_FEATURE_SWITCHES)) \
	-D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C \
	-DDXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM2_9 -DOSVGPU_WDDM_MINIPORT \
	-Wno-ignored-pragmas -Wno-unknown-attributes -Wno-pragma-pack -Wno-visibility \
	-Iinclude -I$(SDK_SHARED) -I$(WDK_SHARED) -I$(WDK_KM)/crt -I$(WDK_KM)

wddm-check:
	test -n "$(SDK_SHARED)" -a -n "$(WDK_SHARED)" -a -n "$(WDK_KM)"
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -c -o $(BUILD)/wddm.o src/kmd/wddm.c

# Offline encoder check for the first Ada compute QMD/PCAS packet. This checks
# serialization and input rejection; it does not submit work to a GPU.
.PHONY: test-compute-dispatch-encoding
test-compute-dispatch-encoding: $(BUILD)/test_compute_dispatch_encoding
	$<

$(BUILD)/test_compute_dispatch_encoding: tests/test_compute_dispatch_encoding.c include/osvgpu/wddm_compute_general.h include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/compute_qmd.h include/osvgpu/wire.h include/osvgpu/wddm_compute_launch.h include/osvgpu/wddm_compute_tiled_profile.h include/osvgpu/spirv_compute.h
	mkdir -p $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -o $@ $<

.PHONY: test-compute-tiles
test-compute-tiles: $(BUILD)/test_compute_tiles
	$<

$(BUILD)/test_compute_tiles: tests/test_compute_tiles.c include/osvgpu/compute_tiles.h include/osvgpu/wire.h
	mkdir -p $(BUILD)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -o $@ $<

# User-mode CPU harness for the real allocation-cleanup MPO callback. It uses
# WDK ABI types but imports no kernel services and never opens a GPU device.
WIN_KERNEL32_IMPORT ?= /usr/x86_64-w64-mingw32/lib/libkernel32.a
$(BUILD)/test_wddm_mpo.exe: tests/test_wddm_mpo.c src/kmd/osvgpu_wddm_mpo.inc src/kmd/osvgpu_wddm_primary.inc
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -O2 -c -o $(BUILD)/test_wddm_mpo.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/test_wddm_mpo.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The GPU-MMU answers and page-table updates, with WDK declarations.
$(BUILD)/test_wddm_gpummu.exe: tests/test_wddm_gpummu.c src/kmd/osvgpu_wddm_gpummu.inc
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -O2 -c -o $(BUILD)/test_wddm_gpummu.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/test_wddm_gpummu.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The GPU virtual-address mapping layer against a fake host.
.PHONY: test-wddm-gpuva
test-wddm-gpuva: $(BUILD)/test_wddm_gpuva.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wddm_gpuva.exe: tests/test_wddm_gpuva.c src/kmd/osvgpu_wddm_gpuva.inc
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/test_wddm_gpuva.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/test_wddm_gpuva.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The miniport's side of that layer, with the real wire encoders.
.PHONY: test-wddm-gpuva-host
test-wddm-gpuva-host: $(BUILD)/test_wddm_gpuva_host.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wddm_gpuva_host.exe: tests/test_wddm_gpuva_host.c src/kmd/osvgpu_wddm_gpuva.inc src/kmd/osvgpu_wddm_gpuva_host.inc $(BUILD)/wire-wddm.obj include/osvgpu/wire.h
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/test_wddm_gpuva_host.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/test_wddm_gpuva_host.obj $(BUILD)/wire-wddm.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

WDDM_REPLAY_SOURCES = src/kmd/wddm.c $(wildcard src/kmd/osvgpu_wddm_*.inc) \
  src/kmd/osvgpu_wddm_cursor.h \
  src/osvgpu_rgba8_4x_resolve.h src/osvgpu_tessellation_draw.h

# Exercise the stop DDIs with WDK declarations and mocked kernel services.
.PHONY: test-wddm-stop
test-wddm-stop: $(BUILD)/test_wddm_stop.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wddm_stop.exe: tests/test_wddm_stop.c \
  src/kmd/osvgpu_wddm_stretch.c $(WDDM_REPLAY_SOURCES) tests/wddm_stop_services.inc \
  $(BUILD)/wire-wddm.obj include/osvgpu/draw.h include/osvgpu/texture.h include/osvgpu/wire.h \
  include/osvgpu/wddm_compute_launch.h include/osvgpu/wddm_compute_general.h \
  include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/compute_qmd.h \
  include/osvgpu/spirv_compute.h include/osvgpu/wddm_compute_store_profile.h \
  $(BUILD)/kmd-symbols.config
	$(CLANG) $(WDDM_CFLAGS) -I$(BUILD) -Isrc/kmd -O2 -Werror=incompatible-function-pointer-types -c -o $(BUILD)/test_wddm_stop.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/test_wddm_stop.obj $(BUILD)/wire-wddm.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

.PHONY: test-wddm-present-pitch
test-wddm-present-pitch: $(BUILD)/test_wddm_present_pitch.exe
	$(WINDOWS_TEST_RUNNER) "$<"

# The complete adapter embeds capture and submission state used by the replay.
$(BUILD)/test_wddm_present_pitch.exe: tests/test_wddm_present_pitch.c \
  src/kmd/osvgpu_wddm_stretch.c $(WDDM_REPLAY_SOURCES) tests/wddm_present_services.inc \
  $(BUILD)/wire-wddm.obj include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h \
  include/osvgpu/texture.h include/osvgpu/draw.h $(BUILD)/kmd-symbols.config \
  include/osvgpu/wddm_compute_launch.h include/osvgpu/wddm_compute_general.h \
  include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/compute_qmd.h \
  include/osvgpu/spirv_compute.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h
	$(CLANG) $(WDDM_CFLAGS) -I$(BUILD) -O2 -mno-stack-arg-probe -c -o $(BUILD)/test_wddm_present_pitch.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /stack:67108864,16777216 /out:$@ \
	  $(BUILD)/test_wddm_present_pitch.obj $(BUILD)/wire-wddm.obj $(WIN_KERNEL32_IMPORT) \
	  /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Offline, opt-in C6 replay using the current Render, Patch, and Submit bodies.
.PHONY: test-wddm-c6-callbacks
test-wddm-c6-callbacks: $(BUILD)/test_wddm_c6_callbacks.exe
	$(WINDOWS_TEST_RUNNER) "$<"

# Force the opt-in branch even when the normal SYS configuration leaves it off.
C6_WDDM_CFLAGS = $(WDDM_CFLAGS) -UOSVGPU_EXPERIMENTAL_CLEAR_REFERENCE -DOSVGPU_EXPERIMENTAL_CLEAR_REFERENCE=1 -DOSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
$(BUILD)/test_wddm_c6_callbacks.exe: tests/test_wddm_c6_callbacks.c \
  include/osvgpu/umd_protocol.h include/osvgpu/wddm_compute_launch.h \
  include/osvgpu/wddm_compute_general.h include/osvgpu/wddm_compute_general_protocol.h \
  include/osvgpu/wddm_compute_store_profile.h include/osvgpu/compute_qmd.h $(WDDM_REPLAY_SOURCES) \
  tests/wddm_c6_services.inc src/shader.c src/wire.c src/draw.c include/osvgpu/draw.h \
  include/osvgpu/texture.h include/osvgpu/escape.h $(BUILD)/kmd-symbols.config \
  include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/spirv_compute.h \
  include/osvgpu/compiler.h $(DRAW_INTERNAL_HEADERS) tests/c6_virtual_host.inc
	$(CLANG) $(C6_WDDM_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -c -o $(BUILD)/c6-callbacks.obj $<
	$(CLANG) $(C6_WDDM_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/c6-shader.obj src/shader.c
	$(CLANG) $(C6_WDDM_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/c6-wire.obj src/wire.c
	$(CLANG) $(C6_WDDM_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/c6-draw.obj src/draw.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-callbacks.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The same replay with GPU virtual addressing claimed, followed by virtual
# submission on a stand-in host and GPU (tests/test_wddm_virtual_cases.inc).
.PHONY: test-wddm-virtual
test-wddm-virtual: $(BUILD)/test_wddm_virtual.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_CFLAGS = $(C6_WDDM_CFLAGS) -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=1
C6_VIRTUAL_INPUTS = tests/test_wddm_virtual_connections.inc $(BUILD)/test_wddm_c6_callbacks.exe tests/c6_virtual_host.inc tests/test_wddm_virtual_cases.inc tests/test_wddm_virtual_faults.inc tests/test_wddm_virtual_escapes.inc tests/mgmt_escape_inputs.h tests/run9_nvenc_packets.inc include/osvgpu/nvumd_escape.h tests/test_wddm_virtual_probe_cases.inc src/kmd/osvgpu_wddm_gpuva.inc src/kmd/osvgpu_wddm_gpuva_host.inc src/kmd/osvgpu_wddm_gpuva_overlap.inc src/kmd/osvgpu_wddm_virtual.inc include/osvgpu/nvumd_submit.h include/osvgpu/wire.h tests/standin_methods.inc include/osvgpu/escape.h
$(BUILD)/test_wddm_virtual.exe: $(C6_VIRTUAL_INPUTS)
	$(CLANG) $(C6_VIRTUAL_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual.obj tests/test_wddm_c6_callbacks.c
	$(CLANG) $(C6_VIRTUAL_CFLAGS) -O2 -mno-stack-arg-probe -c -o $(BUILD)/c6-virtual-wire.obj src/wire.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The same suite with the card #175 overlap probe built in (test-only switch
# OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE): every case above, then the probe
# against stand-in hosts that answer overlaps in different ways
# (tests/test_wddm_virtual_probe_cases.inc).
.PHONY: test-wddm-virtual-probe
test-wddm-virtual-probe: $(BUILD)/test_wddm_virtual_probe.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_PROBE_CFLAGS = $(C6_VIRTUAL_CFLAGS) -UOSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE -DOSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE=1
$(BUILD)/test_wddm_virtual_probe.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_PROBE_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-probe.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-probe.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The same suite with the card #600 compute bind built in (switch
# OSVGPU_INTERNAL_COMPUTE_BIND): every virtual channel binds its compute object
# on subchannel 1 as it is made (tests/test_wddm_virtual_cases.inc).
.PHONY: test-wddm-virtual-compute-bind
test-wddm-virtual-compute-bind: $(BUILD)/test_wddm_virtual_compute_bind.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_BIND_CFLAGS = $(C6_VIRTUAL_CFLAGS) -UOSVGPU_INTERNAL_COMPUTE_BIND -DOSVGPU_INTERNAL_COMPUTE_BIND=1
$(BUILD)/test_wddm_virtual_compute_bind.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_BIND_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-bind.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-bind.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Revert control for card #606: the compute-bind suite with the copy object
# on subchannel 4 left out (OSVGPU_INTERNAL_VIRTUAL_CE=0) but expected. It
# must fail at the first copy-engine case.
.PHONY: test-wddm-virtual-ce-revert
test-wddm-virtual-ce-revert: $(BUILD)/test_wddm_virtual_ce_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_ce_revert.log 2>&1; then \
	  echo "revert control passed: the copy-engine cases do not detect the change"; exit 1; fi
	grep -q '^virtual copy engine: GRCE instance 0' $(BUILD)/test_wddm_virtual_ce_revert.log
	if grep -q '^virtual copy engine cases passed' $(BUILD)/test_wddm_virtual_ce_revert.log; then exit 1; fi
	echo "copy-engine revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_ce_revert.log)"

C6_VIRTUAL_CE_REVERT_CFLAGS = $(C6_VIRTUAL_BIND_CFLAGS) -UOSVGPU_INTERNAL_VIRTUAL_CE -DOSVGPU_INTERNAL_VIRTUAL_CE=0 -DOSVGPU_TEST_EXPECT_VIRTUAL_CE=1
$(BUILD)/test_wddm_virtual_ce_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_CE_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-ce-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-ce-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The compute-bind suite with the card #601 switch on
# (OSVGPU_INTERNAL_NVUMD_SUBMIT): NVIDIA's single-connection NVDA list goes onto
# the process channel after the bind, then the fence
# (tests/test_wddm_virtual_cases.inc).
.PHONY: test-wddm-virtual-nvumd
test-wddm-virtual-nvumd: $(BUILD)/test_wddm_virtual_nvumd.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_NVUMD_CFLAGS = $(C6_VIRTUAL_BIND_CFLAGS) -UOSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD -DOSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD=1 -UOSVGPU_INTERNAL_NVUMD_SUBMIT -DOSVGPU_INTERNAL_NVUMD_SUBMIT=1
$(BUILD)/test_wddm_virtual_nvumd.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_NVUMD_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-nvumd.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-nvumd.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Replay the run-11b placement in a modeled process VAS, with its control.
$(BUILD)/test_wddm_4g%.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_NVUMD_CFLAGS) -DOSVGPU_TEST_NVUMD_4G=1 -UOSVGPU_INTERNAL_NVUMD_4G_RESERVATION -DOSVGPU_INTERNAL_NVUMD_4G_RESERVATION=$* -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-4g$*.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-4g$*.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Repeat the recorded NVENC allocation lifecycle on a single live process.
$(BUILD)/test_wddm_churn%.exe: tests/test_wddm_churn.c $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_CFLAGS) -UOSVGPU_INTERNAL_NVUMD_CONNECTIONS -DOSVGPU_INTERNAL_NVUMD_CONNECTIONS=1 -UOSVGPU_INTERNAL_CTX_RECREATE -DOSVGPU_INTERNAL_CTX_RECREATE=1 -UOSVGPU_INTERNAL_NVUMD_4G_RESERVATION -DOSVGPU_INTERNAL_NVUMD_4G_RESERVATION=1 -UOSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE -DOSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE=$* -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/churn$*.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/churn$*.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

.PHONY: test-wddm-alloc-scope
test-wddm-alloc-scope: $(BUILD)/test_wddm_alloc_scope.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wddm_alloc_scope.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_NVUMD_CFLAGS) -UOSVGPU_INTERNAL_ALLOC_FAIL_SCOPED -DOSVGPU_INTERNAL_ALLOC_FAIL_SCOPED=1 -UOSVGPU_INTERNAL_NVUMD_BIG_ALLOC -DOSVGPU_INTERNAL_NVUMD_BIG_ALLOC=1 -DOSVGPU_TEST_ALLOC_SCOPE -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-alloc-scope.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-alloc-scope.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a


# Its revert control: the kernel built with the switch off and the cases
# expecting it on. It must fail at the first switch-on case.
.PHONY: test-wddm-virtual-nvumd-revert
test-wddm-virtual-nvumd-revert: $(BUILD)/test_wddm_virtual_nvumd_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_nvumd_revert.log 2>&1; then \
	  echo "revert control passed: the switch-on cases do not detect the switch"; exit 1; fi
	grep -q '^nvumd switch-on: single-connection packet' $(BUILD)/test_wddm_virtual_nvumd_revert.log
	if grep -q '^nvumd switch-on cases passed' $(BUILD)/test_wddm_virtual_nvumd_revert.log; then exit 1; fi
	echo "nvumd revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_nvumd_revert.log)"

C6_VIRTUAL_NVUMD_REVERT_CFLAGS = $(C6_VIRTUAL_BIND_CFLAGS) -UOSVGPU_INTERNAL_NVUMD_SUBMIT -DOSVGPU_INTERNAL_NVUMD_SUBMIT=0 -DOSVGPU_TEST_EXPECT_NVUMD_SUBMIT=1
$(BUILD)/test_wddm_virtual_nvumd_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_NVUMD_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-nvumd-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-nvumd-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Revert control for card #607's aperture: the NVDA kernel built with the
# 256 MiB aperture of builds without GPU-MMU. It must fail at the 1 GiB check.
.PHONY: test-wddm-virtual-aperture-revert
test-wddm-virtual-aperture-revert: $(BUILD)/test_wddm_virtual_aperture_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_aperture_revert.log 2>&1; then \
	  echo "revert control passed: the 1 GiB aperture check does not detect a 256 MiB aperture"; exit 1; fi
	grep -q '^GPU-MMU aperture segment: size=0x10000000 commit=0x10000000' $(BUILD)/test_wddm_virtual_aperture_revert.log
	grep -qF 'segments[0].Size == expected' $(BUILD)/test_wddm_virtual_aperture_revert.log
	echo "aperture revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_aperture_revert.log)"

C6_VIRTUAL_APERTURE_REVERT_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -DOSVGPU_APERTURE_PAGE_COUNT=65536u
$(BUILD)/test_wddm_virtual_aperture_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_APERTURE_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-aperture-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-aperture-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The NVDA suite with the card #603 switch on
# (OSVGPU_INTERNAL_NVUMD_CONNECTIONS): a CUDA context's other connections get
# channels in the process's TSG, and an NVDA packet's entry k runs on channel k
# (tests/test_wddm_virtual_connections.inc).
.PHONY: test-wddm-virtual-connections
test-wddm-virtual-connections: $(BUILD)/test_wddm_virtual_connections.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_CONNECTIONS_INPUTS = $(C6_VIRTUAL_INPUTS) include/osvgpu/nvumd_context.h include/osvgpu/nvumd_record.h
C6_VIRTUAL_CONNECTIONS_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -UOSVGPU_INTERNAL_CTX_RECREATE -DOSVGPU_INTERNAL_CTX_RECREATE=1 -UOSVGPU_INTERNAL_NVUMD_CONNECTIONS -DOSVGPU_INTERNAL_NVUMD_CONNECTIONS=1
$(BUILD)/test_wddm_virtual_connections.exe: $(C6_VIRTUAL_CONNECTIONS_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_CONNECTIONS_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-connections.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-connections.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Its revert control: the kernel built with the switch off and the cases
# expecting it on. It must fail at the first case that needs another channel.
.PHONY: test-wddm-virtual-connections-revert
test-wddm-virtual-connections-revert: $(BUILD)/test_wddm_virtual_connections_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_connections_revert.log 2>&1; then \
	  echo "revert control passed: the connection cases do not detect the switch"; exit 1; fi
	grep -q '^nvumd connections: two-connection context' $(BUILD)/test_wddm_virtual_connections_revert.log
	if grep -q '^nvumd connections cases passed' $(BUILD)/test_wddm_virtual_connections_revert.log; then exit 1; fi
	echo "connections revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_connections_revert.log)"

C6_VIRTUAL_CONNECTIONS_REVERT_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -UOSVGPU_INTERNAL_NVUMD_CONNECTIONS -DOSVGPU_INTERNAL_NVUMD_CONNECTIONS=0 -DOSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS=1
$(BUILD)/test_wddm_virtual_connections_revert.exe: $(C6_VIRTUAL_CONNECTIONS_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_CONNECTIONS_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-connections-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-connections-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The NVDA suite with the card #604 switch on (OSVGPU_INTERNAL_VIRTUAL_FAULTS):
# an RC error notification on a virtual head is reported as DMA_FAULTED at
# once, and a context whose channel a reset took is lost
# (tests/test_wddm_virtual_faults.inc).
.PHONY: test-wddm-virtual-faults
test-wddm-virtual-faults: $(BUILD)/test_wddm_virtual_faults.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_FAULTS_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -UOSVGPU_INTERNAL_VIRTUAL_FAULTS -DOSVGPU_INTERNAL_VIRTUAL_FAULTS=1
$(BUILD)/test_wddm_virtual_faults.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_FAULTS_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-faults.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-faults.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Its revert control: the kernel built with the switch off and the cases
# expecting it on. It must fail at the channel-error case.
.PHONY: test-wddm-virtual-faults-revert
test-wddm-virtual-faults-revert: $(BUILD)/test_wddm_virtual_faults_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_faults_revert.log 2>&1; then \
	  echo "revert control passed: the fault cases do not detect the switch"; exit 1; fi
	if grep -q '^virtual faults cases passed' $(BUILD)/test_wddm_virtual_faults_revert.log; then exit 1; fi
	echo "faults revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_faults_revert.log)"

C6_VIRTUAL_FAULTS_REVERT_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -UOSVGPU_INTERNAL_VIRTUAL_FAULTS -DOSVGPU_INTERNAL_VIRTUAL_FAULTS=0 -DOSVGPU_TEST_EXPECT_VIRTUAL_FAULTS=1
$(BUILD)/test_wddm_virtual_faults_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_FAULTS_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-faults-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-faults-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Card #605's revert control: the GPU-MMU kernel built without the
# PROVISIONAL escapes (OSVGPU_NVESC_PROVISIONAL_605=0) and the cases expecting
# them accepted. It must fail at the accepted form.
.PHONY: test-wddm-virtual-escapes-revert
test-wddm-virtual-escapes-revert: $(BUILD)/test_wddm_virtual_escapes_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_escapes_revert.log 2>&1; then \
	  echo "revert control passed: the escape cases do not detect the change"; exit 1; fi
	grep -q '^nvumd provisional escapes: accepted form' $(BUILD)/test_wddm_virtual_escapes_revert.log
	if grep -q '^nvumd provisional escapes passed' $(BUILD)/test_wddm_virtual_escapes_revert.log; then exit 1; fi
	echo "escapes revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_escapes_revert.log)"

C6_VIRTUAL_ESCAPES_REVERT_CFLAGS = $(C6_VIRTUAL_CFLAGS) -DOSVGPU_NVESC_PROVISIONAL_605=0 -DOSVGPU_TEST_EXPECT_NVESC_PROVISIONAL=1
$(BUILD)/test_wddm_virtual_escapes_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_ESCAPES_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-escapes-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-escapes-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Card #607's revert control: the GPU-MMU NVUMD kernel built without the CUDA
# limit reply (OSVGPU_NVESC_CUDA_LIMIT_607=0) and the cases expecting it. It
# must fail at the accepted form.
.PHONY: test-wddm-virtual-cuda-limit-revert
test-wddm-virtual-cuda-limit-revert: $(BUILD)/test_wddm_virtual_cuda_limit_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_cuda_limit_revert.log 2>&1; then \
	  echo "revert control passed: the CUDA limit cases do not detect the change"; exit 1; fi
	grep -q '^nvumd cuda limit: accepted form' $(BUILD)/test_wddm_virtual_cuda_limit_revert.log
	if grep -q '^nvumd cuda limit: refused trace' $(BUILD)/test_wddm_virtual_cuda_limit_revert.log; then exit 1; fi
	echo "CUDA limit revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_cuda_limit_revert.log)"

C6_VIRTUAL_CUDA_LIMIT_REVERT_CFLAGS = $(C6_VIRTUAL_NVUMD_CFLAGS) -DOSVGPU_NVESC_CUDA_LIMIT_607=0 -DOSVGPU_TEST_EXPECT_NVESC_CUDA_LIMIT=1
$(BUILD)/test_wddm_virtual_cuda_limit_revert.exe: $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_CUDA_LIMIT_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-cuda-limit-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-cuda-limit-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Card #607's discovery build: the NVDA suite with the nvumd-discover
# profile's kernel switches (nvumd-probe plus OSVGPU_DIAGNOSTIC_NVESC_DISCOVER).
.PHONY: test-wddm-virtual-discover
test-wddm-virtual-discover: $(BUILD)/test_wddm_virtual_discover.exe
	$(WINDOWS_TEST_RUNNER) "$<"

C6_VIRTUAL_DISCOVER_CFLAGS = $(C6_VIRTUAL_FAULTS_CFLAGS) -UOSVGPU_DIAGNOSTIC_NVESC_DISCOVER -DOSVGPU_DIAGNOSTIC_NVESC_DISCOVER=1
$(BUILD)/test_wddm_virtual_discover.exe: $(C6_VIRTUAL_INPUTS) tests/wddm_c6_services.inc $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-discover.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-discover.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Generate TRACE_FIXTURE with tests/tools/trace2replay.py. FORCE also rebuilds
# when the caller switches between existing fixtures with older timestamps.
.PHONY: test_wddm_virtual_trace_replay
test_wddm_virtual_trace_replay: $(BUILD)/test_wddm_virtual_trace_replay.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wddm_virtual_trace_replay.exe: tests/test_wddm_virtual_trace_replay.c tests/trace_replay_paging.inc $(TRACE_FIXTURE) $(C6_VIRTUAL_INPUTS) $(BUILD)/test_wddm_virtual.exe FORCE
	@test -f "$(TRACE_FIXTURE)" || { echo "set TRACE_FIXTURE to a generated .inc file"; exit 1; }
	$(CLANG) $(C6_VIRTUAL_DISCOVER_CFLAGS) -DOSVGPU_TRACE_FIXTURE='"$(abspath $(TRACE_FIXTURE))"' -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/trace-replay.obj $<
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/trace-replay.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Its revert control: the same kernel with the switch off and the cases
# expecting it on. It must fail at the first answered control.
.PHONY: test-wddm-virtual-discover-revert
test-wddm-virtual-discover-revert: $(BUILD)/test_wddm_virtual_discover_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_discover_revert.log 2>&1; then \
	  echo "revert control passed: the discovery cases do not detect the switch"; exit 1; fi
	grep -q '^nvumd discovery: unknown RM controls' $(BUILD)/test_wddm_virtual_discover_revert.log
	if grep -q '^nvumd discovery passed' $(BUILD)/test_wddm_virtual_discover_revert.log; then exit 1; fi
	echo "discovery revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_discover_revert.log)"

C6_VIRTUAL_DISCOVER_REVERT_CFLAGS = $(C6_VIRTUAL_FAULTS_CFLAGS) -UOSVGPU_DIAGNOSTIC_NVESC_DISCOVER -DOSVGPU_DIAGNOSTIC_NVESC_DISCOVER=0 -DOSVGPU_TEST_EXPECT_DISCOVER=1
$(BUILD)/test_wddm_virtual_discover_revert.exe: $(C6_VIRTUAL_INPUTS) tests/wddm_c6_services.inc $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-discover-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-discover-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Card #609's revert control: the discovery build without the pointer-form RM
# control and the blind 0x0100000F answer (OSVGPU_NVESC_DISCOVER_609=0) and
# the cases expecting them. It must fail at the pointer form.
.PHONY: test-wddm-virtual-discover-609-revert
test-wddm-virtual-discover-609-revert: $(BUILD)/test_wddm_virtual_discover_609_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_discover_609_revert.log 2>&1; then \
	  echo "revert control passed: the #609 cases do not detect the change"; exit 1; fi
	grep -q '^nvumd discovery passed' $(BUILD)/test_wddm_virtual_discover_609_revert.log
	grep -q '^nvumd 609: pointer form' $(BUILD)/test_wddm_virtual_discover_609_revert.log
	if grep -q '^nvumd 609: pointer form refusals' $(BUILD)/test_wddm_virtual_discover_609_revert.log; then exit 1; fi
	if grep -q '^nvumd 609 passed' $(BUILD)/test_wddm_virtual_discover_609_revert.log; then exit 1; fi
	echo "#609 revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_discover_609_revert.log)"

C6_VIRTUAL_DISCOVER_609_REVERT_CFLAGS = $(C6_VIRTUAL_DISCOVER_CFLAGS) -DOSVGPU_NVESC_DISCOVER_609=0 -DOSVGPU_TEST_EXPECT_DISCOVER_609=1
$(BUILD)/test_wddm_virtual_discover_609_revert.exe: $(C6_VIRTUAL_INPUTS) tests/wddm_c6_services.inc $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_609_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-discover-609-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-discover-609-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# The same revert with the pointer-form cases skipped (R609d): the blind
# 0x0100000F cases must fail on their own.
.PHONY: test-wddm-virtual-discover-609-blind-revert
test-wddm-virtual-discover-609-blind-revert: $(BUILD)/test_wddm_virtual_discover_609_blind_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_discover_609_blind_revert.log 2>&1; then \
	  echo "revert control passed: the blind cases do not detect the change"; exit 1; fi
	grep -q '^nvumd 609: 0x0100000f answered blind' $(BUILD)/test_wddm_virtual_discover_609_blind_revert.log
	if grep -q '^nvumd 609: pointer form' $(BUILD)/test_wddm_virtual_discover_609_blind_revert.log; then exit 1; fi
	if grep -q '^nvumd 609: blind passed' $(BUILD)/test_wddm_virtual_discover_609_blind_revert.log; then exit 1; fi
	echo "#609 blind revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_discover_609_blind_revert.log)"

C6_VIRTUAL_DISCOVER_609_BLIND_REVERT_CFLAGS = $(C6_VIRTUAL_DISCOVER_609_REVERT_CFLAGS) -DOSVGPU_TEST_609_BLIND_ONLY=1
$(BUILD)/test_wddm_virtual_discover_609_blind_revert.exe: $(C6_VIRTUAL_INPUTS) tests/wddm_c6_services.inc $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_609_BLIND_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-discover-609-blind-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-discover-609-blind-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Card #609 609/2's revert control: the discovery build without the kind-0x80
# allocation (OSVGPU_NVUMD_ALLOC_KIND80_609=0) and the cases expecting it. It
# must fail at the kind-0x80 descriptor, after the escape cases passed.
.PHONY: test-wddm-virtual-discover-kind80-revert
test-wddm-virtual-discover-kind80-revert: $(BUILD)/test_wddm_virtual_discover_kind80_revert.exe
	if $(WINDOWS_TEST_RUNNER) "$<" > $(BUILD)/test_wddm_virtual_discover_kind80_revert.log 2>&1; then \
	  echo "revert control passed: the kind-0x80 cases do not detect the change"; exit 1; fi
	grep -q '^nvumd 609: blind passed' $(BUILD)/test_wddm_virtual_discover_kind80_revert.log
	grep -q '^nvumd 609: kind 0x80 allocation' $(BUILD)/test_wddm_virtual_discover_kind80_revert.log
	if grep -q '^nvumd 609: kind 0x80 passed' $(BUILD)/test_wddm_virtual_discover_kind80_revert.log; then exit 1; fi
	echo "kind-0x80 revert control failed as required: $$(tail -n 1 $(BUILD)/test_wddm_virtual_discover_kind80_revert.log)"

C6_VIRTUAL_DISCOVER_KIND80_REVERT_CFLAGS = $(C6_VIRTUAL_DISCOVER_CFLAGS) -DOSVGPU_NVUMD_ALLOC_KIND80_609=0 -DOSVGPU_TEST_EXPECT_KIND80_609=1
$(BUILD)/test_wddm_virtual_discover_kind80_revert.exe: $(C6_VIRTUAL_INPUTS) tests/wddm_c6_services.inc $(BUILD)/test_wddm_virtual.exe
	$(CLANG) $(C6_VIRTUAL_DISCOVER_KIND80_REVERT_CFLAGS) -O2 -mno-stack-arg-probe -I$(BUILD) -Isrc/kmd -Itests -c -o $(BUILD)/c6-virtual-discover-kind80-revert.obj tests/test_wddm_c6_callbacks.c
	$(LLD_LINK) /entry:mainCRTStartup /subsystem:console /nodefaultlib /out:$@ \
	  $(BUILD)/c6-virtual-discover-kind80-revert.obj $(BUILD)/c6-shader.obj $(BUILD)/c6-virtual-wire.obj $(BUILD)/c6-draw.obj \
	  $(WIN_KERNEL32_IMPORT) /usr/x86_64-w64-mingw32/lib/libmsvcrt.a

# Link a real WDDM miniport image. The WDK display support library requires
# BufferOverflowK.lib for its compiler security-cookie helpers.
wddm: $(WDDM_OUTPUTS)

WINRC ?= x86_64-w64-mingw32-windres
WDDM_DRIVER_VER ?=

# Managed builds supply their own osvgpu-gen link; standalone builds can use
# an installed link from PATH or set OSVGPU_GEN explicitly.
WDDM_PACKAGE_TOOL = $(or $(OSVGPU_GEN),osvgpu-gen)
release_shell_quote = '$(subst ','"'"',$(1))'

WDDM_INF_SOURCE := src/kmd/osvgpu-wddm.inf
ifneq ($(filter nvumd-probe nvumd-discover nvumd-all,$(OSVGPU_PACKAGE_PROFILE)),)
NVUMD_FILES := $(strip $(file <src/kmd/nvumd-files.txt))
WDDM_INF_SOURCE := $(BUILD)/nvumd-base.inf
ifneq ($(filter nvumd-probe nvumd-discover,$(OSVGPU_PACKAGE_PROFILE)),)
UVM_SYS := osvgpu-uvm.sys
WDDM_INF_SOURCE := $(BUILD)/nvumd-companion.inf
$(WDDM_INF_SOURCE): $(BUILD)/nvumd-base.inf src/kmd/uvm-service.inf.inc
	mkdir -p $(BUILD)
	sed -e '/^\[SourceDisksFiles\]/a osvgpu-uvm.sys=1' \
	    -e '/^\[OsVgpu.Files\]/a osvgpu-uvm.sys' \
	    -e '/^\[OsVgpu_Install.Services\]/a AddService=osvgpu-uvm,0x800,OsVgpu_UvmService' $< > $@
	cat src/kmd/uvm-service.inf.inc >> $@
endif

$(BUILD)/nvumd-base.inf: src/kmd/osvgpu-wddm.inf src/kmd/nvumd-files.txt tools/nvumd_inf.py
	@mkdir -p "$(@D)"
	python3 tools/nvumd_inf.py $< src/kmd/nvumd-files.txt "$@"

.PHONY: stage-nvumd-files
stage-nvumd-files:
	@test -n "$(CUDA_FIXTURE_DIR)" || { echo "nvumd package requires the extended CUDA fixture" >&2; exit 1; }
	@mkdir -p "$(OSVGPU_PACKAGE_DIR)"
	@set -e; for member in $(NVUMD_FILES); do \
	  cp "$(CUDA_FIXTURE_DIR)/$$member" "$(OSVGPU_PACKAGE_DIR)/$$member"; \
	done
wddm-package: stage-nvumd-files
endif

$(BUILD)/osvgpu-uvm.sys: src/kmd/uvm.c include/osvgpu/uvm_trace.h
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) -O2 -c -o $(BUILD)/uvm.obj $<
	$(LLD_LINK) /driver /subsystem:native /entry:DriverEntry /nodefaultlib /out:$@ $(BUILD)/uvm.obj \
	  "$(WDK_KM_LIB)/wdmsec.lib" "$(WDK_KM_LIB)/ntoskrnl.lib" "$(WDK_KM_LIB)/BufferOverflowK.lib"

$(BUILD)/wddm-version.inf: $(WDDM_INF_SOURCE) FORCE
	$(WDDM_PACKAGE_TOOL) windows-version inf "$<" "$@" $(if $(strip $(WDDM_DRIVER_VER)),$(call release_shell_quote,$(WDDM_DRIVER_VER)))

$(BUILD)/%-version.rc: $(BUILD)/wddm-version.inf
	$(WDDM_PACKAGE_TOOL) windows-version "$*" "$<" "$@"

$(BUILD)/wgl-version.rc: src/kmd/osvgpu-wgl.inf
	$(WDDM_PACKAGE_TOOL) windows-version wgl "$<" "$@"

$(BUILD)/%-version.obj: $(BUILD)/%-version.rc
	$(WINRC) -O coff -i $< -o $@

$(WDDM_OUTPUTS) &: $(BUILD)/wddm.obj $(BUILD)/wire-wddm.obj $(BUILD)/draw-wddm.obj $(BUILD)/stretch-wddm.obj $(BUILD)/kmd-version.obj Makefile
	test -n "$(SDK_SHARED)" -a -n "$(WDK_SHARED)" -a -n "$(WDK_KM)" -a -n "$(WDK_KM_LIB)"
	test -f "$(WDK_KM_LIB)/displib.lib" -a -f "$(WDK_KM_LIB)/ntoskrnl.lib" -a -f "$(WDK_KM_LIB)/hal.lib" -a -f "$(WDK_KM_LIB)/BufferOverflowK.lib"
	$(LLD_LINK) /dll /driver /entry:DriverEntry /subsystem:native /nodefaultlib /out:$(BUILD)/osvgpu-wddm.sys $(WDDM_DEBUG_LINK) \
	  /section:.retplne,R \
	  $(BUILD)/wddm.obj $(BUILD)/wire-wddm.obj $(BUILD)/draw-wddm.obj $(BUILD)/stretch-wddm.obj $(BUILD)/kmd-version.obj \
	  "$(WDK_KM_LIB)/displib.lib" "$(WDK_KM_LIB)/ntoskrnl.lib" \
	  "$(WDK_KM_LIB)/hal.lib" "$(WDK_KM_LIB)/BufferOverflowK.lib"

$(BUILD)/host-test-switch.config: FORCE
	mkdir -p $(BUILD)
	@set -e; tmp="$@.tmp.$$$$"; trap 'rm -f "$$tmp"' 0; \
	  printf '%s\n' '$(HOST_TEST_SWITCH)' > "$$tmp"; \
	  cmp -s "$$tmp" "$@" || mv "$$tmp" "$@"

$(BUILD)/kmd-symbols.config: FORCE
	mkdir -p $(BUILD)
	@set -e; tmp="$@.tmp.$$$$"; trap 'rm -f "$$tmp"' 0; \
	  printf '%s\n' $(call feature_values,OSVGPU_KMD_SYMBOLS $(SYS_FEATURE_SWITCHES)) > "$$tmp"; \
	  cmp -s "$$tmp" "$@" || mv "$$tmp" "$@"

$(BUILD)/wddm.obj: src/kmd/wddm.c src/kmd/osvgpu_wddm_cursor.h include/osvgpu/nvumd_record.h src/osvgpu_rgba8_4x_resolve.h include/osvgpu/wddm_compute_launch.h include/osvgpu/wddm_compute_general.h include/osvgpu/wddm_compute_general_protocol.h include/osvgpu/wddm_compute_store_profile.h include/osvgpu/compute_qmd.h include/osvgpu/spirv_compute.h src/kmd/osvgpu_wddm_mpo.inc src/kmd/osvgpu_wddm_modes.inc src/kmd/osvgpu_wddm_gpummu.inc src/kmd/osvgpu_wddm_gpuva.inc src/kmd/osvgpu_wddm_gpuva_host.inc src/kmd/osvgpu_wddm_gpuva_overlap.inc src/kmd/osvgpu_wddm_virtual.inc include/osvgpu/nvumd_submit.h src/kmd/osvgpu_wddm_shared_trace.inc src/kmd/osvgpu_wddm_display_log.inc src/kmd/osvgpu_wddm_va_tags.inc include/osvgpu/texture.h include/osvgpu/mip_layout.h include/osvgpu/wire.h include/osvgpu/escape.h include/osvgpu/umd_protocol.h include/osvgpu/draw.h $(BUILD)/kmd-symbols.config src/kmd/osvgpu_wddm_primary.inc src/kmd/osvgpu_wddm_va_history.inc include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/compiler.h
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) $(WDDM_DEBUG_CFLAGS) -c -o $@ $<

$(BUILD)/wddm.obj: include/osvgpu/rpc_poll.h src/kmd/osvgpu_wddm_ringlog.inc include/osvgpu/ringlog.h

$(BUILD)/draw-wddm.obj: src/draw.c include/osvgpu/shader.h include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h include/osvgpu/draw.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(BUILD)/kmd-symbols.config include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/spirv_compute.h include/osvgpu/compiler.h $(DRAW_INTERNAL_HEADERS)
	$(CLANG) $(WDDM_CFLAGS) $(WDDM_DEBUG_CFLAGS) -c -o $@ $<

# The framebuffer copy's per-pixel loops, the one part of the miniport built with
# optimisation (card #161).
$(BUILD)/stretch-wddm.obj: src/kmd/osvgpu_wddm_stretch.c Makefile $(BUILD)/kmd-symbols.config
	mkdir -p $(BUILD)
	$(CLANG) $(WDDM_CFLAGS) $(WDDM_DEBUG_CFLAGS) -O2 -c -o $@ $<

$(BUILD)/wire-wddm.obj: src/wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(BUILD)/kmd-symbols.config $(DRAW_INTERNAL_HEADERS)
	$(CLANG) $(WDDM_CFLAGS) $(WDDM_DEBUG_CFLAGS) -c -o $@ $<

$(BUILD)/osvgpu.sys: src/kmd/osvgpu.c src/kmd/kmem.c src/wire.c include/osvgpu/wire.h include/osvgpu/ioctl.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(WINCC) -shared -Wl,--subsystem,native -Wl,-e,DriverEntry -nostartfiles -nostdlib \
	  $(WINCFLAGS) -o $@ src/kmd/osvgpu.c src/kmd/kmem.c src/wire.c -lntoskrnl -lhal

$(BUILD)/osvgpu-handshake.exe: src/um/handshake.c include/osvgpu/ioctl.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -o $@ src/um/handshake.c

clean:
	rm -rf $(BUILD)

# Build an isolated, test-signed PnP package, including its signed catalog.
OSVGPU_CERT ?= $(BUILD)/osvgpu-test-leaf.pem
OSVGPU_KEY ?= $(BUILD)/osvgpu-key.pem
OSVGPU_CERT_DER ?= $(BUILD)/osvgpu-test-leaf.cer
OSVGPU_CA_CERT ?= $(BUILD)/osvgpu-test-ca.pem
OSVGPU_CA_KEY ?= $(BUILD)/osvgpu-test-ca-key.pem
OSVGPU_CA_DER ?= $(BUILD)/osvgpu-test-ca.cer
OSVGPU_SIGN ?= osslsigncode
OSVGPU_COMPILER_DLLS = osvgpu-shader-compiler.dll libvkd3d-shader-1.dll libgcc_s_seh-1.dll libwinpthread-1.dll
OSVGPU_D3D10_PACKAGE_HELPERS = osvgpu-d3d10-clear-test.exe osvgpu-d3d10-present-test.exe
OSVGPU_COMPILER_STAGE_ARGS ?=
OSVGPU_CATGEN ?= vendor/generate-cat-file/gencat.sh
OSVGPU_HARDWARE_ID ?= PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE
OSVGPU_CAT_OS ?= _v100_X64_24H2
OSVGPU_CAT_OS_ATTR ?= 2:10.0
OPENSSL ?= openssl
OSVGPU_CA_SERIAL_ARGS ?= -CAcreateserial
$(BUILD)/osvgpu-test-ca-key.pem:
	$(OPENSSL) genrsa -out $@ 2048
$(BUILD)/osvgpu-test-ca.pem: $(OSVGPU_CA_KEY)
	$(OPENSSL) req -new -x509 -key $< -out $@ -days 3650 -sha256 \
	  -subj "/CN=osvgpu test CA" \
	  -addext "basicConstraints=critical,CA:TRUE,pathlen:1" \
	  -addext "keyUsage=critical,keyCertSign,cRLSign" \
	  -addext "subjectKeyIdentifier=hash"
$(BUILD)/osvgpu-test-leaf.csr: $(OSVGPU_KEY)
	$(OPENSSL) req -new -key $< -out $@ -sha256 -subj "/CN=osvgpu test signing" \
	  -addext "basicConstraints=critical,CA:FALSE" \
	  -addext "keyUsage=critical,digitalSignature" \
	  -addext "extendedKeyUsage=codeSigning" \
	  -addext "subjectKeyIdentifier=hash"
$(BUILD)/osvgpu-test-leaf.pem: $(BUILD)/osvgpu-test-leaf.csr $(OSVGPU_CA_CERT) $(OSVGPU_CA_KEY)
	$(OPENSSL) x509 -req -copy_extensions copy -in "$<" -CA "$(OSVGPU_CA_CERT)" -CAkey "$(OSVGPU_CA_KEY)" $(OSVGPU_CA_SERIAL_ARGS) -out "$@" -days 3650 -sha256
$(BUILD)/osvgpu-test-leaf.cer: $(OSVGPU_CERT)
	$(OPENSSL) x509 -in $< -outform DER -out $@
$(BUILD)/osvgpu-test-ca.cer: $(OSVGPU_CA_CERT)
	$(OPENSSL) x509 -in $< -outform DER -out $@

verify-package-certs: $(OSVGPU_CERT_DER) $(OSVGPU_CA_DER)
	test -f "$(OSVGPU_KEY)"
	$(OPENSSL) x509 -in "$(OSVGPU_CERT)" -outform DER | cmp - "$(OSVGPU_CERT_DER)"
	$(OPENSSL) x509 -in "$(OSVGPU_CA_CERT)" -outform DER | cmp - "$(OSVGPU_CA_DER)"

# Produce a new, independently verifiable archive from a clean source revision.
OSVGPU_RELEASE_DIR ?= out/osvgpu-wddm-release
# Keep the caller's existing signing key. Leave default certificates and CA
# key to the isolated build, while resolving caller-supplied paths here.
release_override = $(if $(filter-out file undefined,$(origin $(1))),$(abspath $($(1))))
wddm-release:
	+$(WDDM_PACKAGE_TOOL) package-wddm-release "$(OSVGPU_RELEASE_DIR)" "$(OPENSSL)" "$(MAKE)" \
	  "$(abspath $(OSVGPU_KEY))" "$(call release_override,OSVGPU_CERT)" \
	  "$(call release_override,OSVGPU_CA_CERT)" "$(call release_override,OSVGPU_CA_KEY)" \
	  "$(call release_override,OSVGPU_CERT_DER)" "$(call release_override,OSVGPU_CA_DER)" \
	  "OSVGPU_CATGEN=$(abspath $(OSVGPU_CATGEN))" "SDK_SHARED=$(abspath $(SDK_SHARED))" \
	  "SDK_UM=$(abspath $(SDK_UM))" "WDK_SHARED=$(abspath $(WDK_SHARED))" \
	  "WDK_KM=$(abspath $(WDK_KM))" "WDK_UM=$(abspath $(WDK_UM))" "WDK_KM_LIB=$(abspath $(WDK_KM_LIB))" \
	  -- $(OSVGPU_COMPILER_STAGE_ARGS)

# Raw compiler flag overrides bypass the named SYS configuration.
.PHONY: release-build-flags
release-build-flags: $(BUILD)/kmd-symbols.config $(BUILD)/umd-trace.config $(BUILD)/vulkan-icd-argv.record
	@test "$(origin WDDM_CFLAGS)" = file -a \
	  -z "$(filter-out file undefined,$(origin WDDM_DEBUG_CFLAGS) $(origin WDDM_DEBUG_LINK))" \
	  || { echo 'Release provenance requires the named SYS feature switches'; exit 1; }
	@printf '%s\n' 'OSVGPU_KMD_SYMBOLS $(SYS_FEATURE_SWITCHES)' > "$(BUILD)/sys-release-switches"
	@printf '%s\n' 'OSVGPU_D3D_UMD_INTERFACE_VERSION $(UMD_FEATURE_SWITCHES)' > "$(BUILD)/umd-release-switches"

# Prepare PLAN6 trial media through the same signing and version guard as releases.
# Use a fresh media directory. Receipts and the selector sit beside the package.
.PHONY: wddm-trial-package
wddm-trial-package: wddm-package $(BUILD)/select.exe $(BUILD)/vulkan-icd-argv.record
	cd "$(dir $(abspath $(OSVGPU_PACKAGE_DIR)))" && \
	  package="$(notdir $(abspath $(OSVGPU_PACKAGE_DIR)))" && \
	  cp "$(abspath $(BUILD)/select.exe)" select.exe && \
	  sed -n 's/^DriverVer=//p' "$$package/osvgpu-wddm.inf" > DRIVER-VER && \
	  cp "$(abspath $(BUILD)/vulkan-icd-argv.record)" "$$package/VULKAN-ICD-ARGV" && \
	  sha256sum DRIVER-VER select.exe "$$package"/* > SHA256SUMS

$(BUILD)/select.exe: tools/select_wddm_deferred.c
	mkdir -p "$(BUILD)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -o "$@" "$<" -lsetupapi

# Temporary #594 administrative setup is packaged only with the named nvumd builds.
WDDM_INSTALLER := $(BUILD)/osvgpu-install-wddm.exe
ifneq ($(filter nvumd-probe nvumd-discover nvumd-all,$(OSVGPU_PACKAGE_PROFILE)),)
WDDM_INSTALLER := $(BUILD)/nvumd-install-wddm.exe
endif

OSVGPU_NVUMD_DIR ?= $(if $(ROUNDS_DRIVER_TOOLCHAIN),$(ROUNDS_DRIVER_TOOLCHAIN)/wdk/nvumd)
OSVGPU_NVUMD_CUDA ?= full

.PHONY: stage-wddm-installer
stage-wddm-installer: $(WDDM_INSTALLER)
	mkdir -p "$(OSVGPU_PACKAGE_DIR)"
	cp $(WDDM_INSTALLER) "$(OSVGPU_PACKAGE_DIR)/osvgpu-install-wddm.exe"
ifneq ($(filter nvumd-probe nvumd-discover nvumd-all,$(OSVGPU_PACKAGE_PROFILE)),)
	cp src/um/nvumd-cuda-env.inf "$(OSVGPU_PACKAGE_DIR)/nvumd-cuda-env.inf"
else
	rm -f "$(OSVGPU_PACKAGE_DIR)/nvumd-cuda-env.inf"
endif

wddm-package: stage-wddm-installer $(addprefix $(BUILD)/,$(UVM_SYS)) vulkan-icd $(WDDM_OUTPUTS) $(BUILD)/osvgpu-wddm-umd.dll $(BUILD)/osvgpu-wddm-status.exe $(BUILD)/osvgpu-copy-escape.exe $(BUILD)/osvgpu-ringlog.exe $(BUILD)/osvgpu-graphics-clear-test.exe $(BUILD)/osvgpu-d3d10-clear-test.exe $(BUILD)/osvgpu-d3d10-present-test.exe verify-package-certs $(BUILD)/wddm-version.inf
	$(WDDM_PACKAGE_TOOL) check-miniport-sections "$(BUILD)/osvgpu-wddm.sys"
	$(WDDM_PACKAGE_TOOL) verify-vulkan-argv $(BUILD)/vulkan-icd-argv.record
	$(WDDM_PACKAGE_TOOL) check-umd-exports "$(BUILD)/osvgpu-wddm-umd.dll"
	test -x "$(OSVGPU_CATGEN)"
	mkdir -p "$(OSVGPU_PACKAGE_DIR)"
	python3 -I tools/stage_nvumd.py "$(OSVGPU_PACKAGE_PROFILE)" "$(OSVGPU_NVUMD_DIR)" "$(OSVGPU_NVUMD_CUDA)" "$(BUILD)/wddm-version.inf" "$(OSVGPU_PACKAGE_DIR)" "$(BUILD)/nvumd-catalog.list"
	cp $(BUILD)/osvgpu-wddm-status.exe "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm-status.exe"
	cp $(BUILD)/osvgpu-copy-escape.exe "$(OSVGPU_PACKAGE_DIR)/osvgpu-copy-escape.exe"
	cp $(BUILD)/osvgpu-ringlog.exe "$(OSVGPU_PACKAGE_DIR)/osvgpu-ringlog.exe"
	cp $(BUILD)/osvgpu-graphics-clear-test.exe "$(OSVGPU_PACKAGE_DIR)/osvgpu-graphics-clear-test.exe"
	# Strip the COFF symbol/string overlay from the staged helpers so the
	# catalog generator and verifier hash the same aligned unsigned PE bytes.
	strip_tool="$$($(WINCC) -print-prog-name=strip)" && \
	  for helper in $(OSVGPU_D3D10_PACKAGE_HELPERS); do \
	    "$$strip_tool" --strip-all -o "$(OSVGPU_PACKAGE_DIR)/$$helper" "$(BUILD)/$$helper" || exit 1; \
	  done
	cp $(BUILD)/osvgpu-wddm-umd.dll "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm-umd.dll"
	cp "$(BUILD)/osvgpu-vulkan-x64.json" "$(OSVGPU_PACKAGE_DIR)/osvgpu-vulkan-x64.json"
	rm -f "$(OSVGPU_PACKAGE_DIR)/osvgpu-vulkan-icd.dll"
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu Vulkan ICD" -in "$(BUILD)/osvgpu-vulkan-icd.dll" -out "$(OSVGPU_PACKAGE_DIR)/osvgpu-vulkan-icd.dll"
ifeq ($(OSVGPU_INTERNAL_D3D12),1)
	sh tools/stage_d3d12_compiler.sh "$(OSVGPU_PACKAGE_DIR)" "$(BUILD)/d3d12-compiler" \
	  src/compiler/package/d3d12-x64.pe "$(WDDM_PACKAGE_TOOL)" $(OSVGPU_COMPILER_STAGE_ARGS)
else
	$(WDDM_PACKAGE_TOOL) stage-shader-compiler "$(OSVGPU_PACKAGE_DIR)" $(OSVGPU_COMPILER_STAGE_ARGS)
endif
	cp "$(OSVGPU_CERT_DER)" "$(OSVGPU_PACKAGE_DIR)/osvgpu-test-publisher.cer"
	cp "$(OSVGPU_CA_DER)" "$(OSVGPU_PACKAGE_DIR)/osvgpu-test-root.cer"
	cp "$(OSVGPU_CA_CERT)" "$(OSVGPU_PACKAGE_DIR)/osvgpu-test-root.pem"
	cp "$(OSVGPU_CERT)" "$(OSVGPU_PACKAGE_DIR)/osvgpu-test-publisher.pem"
	cp "$(OSVGPU_CA_CERT)" "$(OSVGPU_PACKAGE_DIR)/osvgpu-test-ca-chain.pem"
	rm -f "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.sys" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm-umd.dll" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat.unsigned" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat"
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu experimental WDDM miniport" -in $(BUILD)/osvgpu-wddm.sys -out "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.sys"
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu experimental D3D adapter DDI" -in "$(BUILD)/osvgpu-wddm-umd.dll" -out "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm-umd.dll"
	for dll in $(OSVGPU_COMPILER_DLLS); do \
	  $(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu shader compiler dependency" -in "$(OSVGPU_PACKAGE_DIR)/$$dll" -out "$(OSVGPU_PACKAGE_DIR)/$$dll.signed" && \
	  mv "$(OSVGPU_PACKAGE_DIR)/$$dll.signed" "$(OSVGPU_PACKAGE_DIR)/$$dll" || exit 1; \
	done
	$(WDDM_PACKAGE_TOOL) check-wddm-version "$(firstword $(WINRC))" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.inf" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.sys"
	rm -f "$(OSVGPU_PACKAGE_DIR)/osvgpu-uvm.sys"
ifneq ($(UVM_SYS),)
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu UVM diagnostic controller" -in "$(BUILD)/$(UVM_SYS)" -out "$(OSVGPU_PACKAGE_DIR)/$(UVM_SYS)"
	printf '%s\n' "$(UVM_SYS)" >> "$(BUILD)/nvumd-catalog.list"
endif
	members=$$(cat "$(BUILD)/nvumd-catalog.list") && cd "$(OSVGPU_PACKAGE_DIR)" && "$(abspath $(OSVGPU_CATGEN))" -o osvgpu-wddm.cat.unsigned -h '$(OSVGPU_HARDWARE_ID)' -O '$(OSVGPU_CAT_OS)' -A '$(OSVGPU_CAT_OS_ATTR)' osvgpu-wddm.inf osvgpu-wddm.sys osvgpu-wddm-umd.dll osvgpu-vulkan-icd.dll osvgpu-vulkan-x64.json $(OSVGPU_COMPILER_DLLS) osvgpu-compiler-notices.txt osvgpu-graphics-clear-test.exe $(OSVGPU_D3D10_PACKAGE_HELPERS) $(NVUMD_FILES) $$members
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu experimental WDDM catalog" -in "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat.unsigned" -out "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat"
	rm "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat.unsigned"
	$(WDDM_PACKAGE_TOOL) check-wddm-media "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.inf"
	$(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -in "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat"
	$(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -in "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.sys" -catalog "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat"
	$(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -in "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm-umd.dll" -catalog "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat"
	for member in $(UVM_SYS) osvgpu-vulkan-icd.dll $(OSVGPU_COMPILER_DLLS) $(OSVGPU_D3D10_PACKAGE_HELPERS); do \
	  $(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -in "$(OSVGPU_PACKAGE_DIR)/$$member" -catalog "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.cat" || exit 1; \
	done
ifeq ($(strip $(OSVGPU_KMD_SYMBOLS)),1)
	cp "$(BUILD)/osvgpu-wddm.pdb" "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.pdb"
else
	rm -f "$(OSVGPU_PACKAGE_DIR)/osvgpu-wddm.pdb"
endif


$(BUILD)/umd-trace.config: FORCE
	mkdir -p $(BUILD)
	@set -e; tmp="$@.tmp.$$$$"; trap 'rm -f "$$tmp"' 0; \
	  printf '%s\n' $(call feature_values,OSVGPU_D3D_UMD_INTERFACE_VERSION $(UMD_FEATURE_SWITCHES)) > "$$tmp"; \
	  cmp -s "$$tmp" "$@" || mv "$$tmp" "$@"

UMD_SOURCES := src/um/osvgpu_umd_stub.c src/um/osvgpu_umd_d3d9.c src/um/osvgpu_umd_d3d9_context.c src/shader.c src/draw.c src/wire.c
UMD_HEADERS := src/um/osvgpu_umd_d3d9_streams.inc src/um/osvgpu_umd_d3d9_limits.h  src/um/osvgpu_umd_vidproc.inc include/osvgpu/video_blit.h include/osvgpu/video_layout.h include/osvgpu/video_retrieval.h src/um/osvgpu_umd_device_slots.inc src/um/osvgpu_umd_d3d9_context.h \
  src/um/osvgpu_umd_compute_public.inc \
  src/um/osvgpu_umd_compute_dx11.inc \
  src/um/osvgpu_umd_video.inc \
  src/um/osvgpu_umd_d3d11_1.inc \
  src/um/osvgpu_umd_d3d11_stubs.inc \
  src/um/osvgpu_umd_d3d9_draw.inc src/um/osvgpu_umd_d3d9_shader.inc src/um/osvgpu_umd_d3d9_translate.inc src/um/osvgpu_umd_d3d9_fixed.inc src/um/osvgpu_umd_d3d9_windows.inc src/um/osvgpu_umd_d3d9_stages.inc src/um/osvgpu_umd_d3d9_stateblock.inc src/um/osvgpu_umd_d3d9_buffer.inc src/um/osvgpu_umd_d3d9_unsupported.inc src/um/osvgpu_d3d9_combiner.h \
	include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/mip_layout.h \
	src/um/osvgpu_umd_retire.inc src/um/osvgpu_umd_upload_trace.inc src/um/osvgpu_umd_shader.inc src/um/osvgpu_umd_rename.inc src/um/osvgpu_umd_pipeline.inc src/um/osvgpu_umd_compute.inc src/um/osvgpu_umd_compute_general.inc src/um/osvgpu_umd_states.inc \
	src/um/osvgpu_umd_draw.inc src/um/osvgpu_umd_so_shader.inc src/um/osvgpu_umd_so_draw.inc src/um/osvgpu_umd_spirv.inc include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h \
	src/um/osvgpu_umd_copy.inc src/um/osvgpu_umd_upload_ring.inc src/um/osvgpu_umd_mip.inc include/osvgpu/draw.h \
	include/osvgpu/shader.h include/osvgpu/compiler.h include/osvgpu/spirv_compute.h include/osvgpu/umd_protocol.h \
	include/osvgpu/wire.h include/dxmini.h
UMD_HEADERS += include/osvgpu/interop_backing.h src/um/osvgpu_umd_compiler_loader.inc src/um/osvgpu_umd_d3d12_copy.inc $(DRAW_INTERNAL_HEADERS)

# Use MinGW's default DLL base for reproducibility while retaining ASLR
# and base relocations.
define link_wddm_umd
	test -f "$(WDK_UM)/d3dumddi.h" -a -f "$(WDK_UM)/d3d10umddi.h" -a -f "$(SDK_UM)/dxgiddi.h"
	$(1) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  $(call feature_defines,$(UMD_FEATURE_SWITCHES)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -shared -Wl,--disable-auto-image-base $(2) -o $@ $(UMD_SOURCES) $(3) -ladvapi32
endef

$(BUILD)/osvgpu-wddm-umd.dll: $(UMD_SOURCES) $(UMD_HEADERS) src/um/osvgpu_umd_d3d12.inc src/um/osvgpu_umd_d3d12_device.inc src/um/osvgpu_umd_d3d12_query.inc src/um/osvgpu_umd_d3d12_indirect.inc src/um/osvgpu_umd_d3d12_queue.inc src/um/osvgpu_umd_d3d12_resource.inc src/um/osvgpu_umd_d3d12_target.inc src/um/osvgpu_umd_d3d12_program.inc src/um/osvgpu_umd_d3d12_draw.inc src/um/osvgpu_umd_d3d12_indexed.inc src/um/osvgpu_umd_d3d12_dispatch.inc src/um/osvgpu_umd_d3d12_views.inc $(BUILD)/umd-version.obj Makefile $(BUILD)/umd-trace.config src/um/osvgpu_umd_d3d12_texture_copy.inc
	test -f "$(WDK_UM)/d3d12umddi.h"
	$(call link_wddm_umd,$(WINCC),,$(BUILD)/umd-version.obj)

# Standalone WoW64 DLL. Never used by the amd64 package recipes.
WIN32CC ?= i686-w64-mingw32-gcc
WIN32RC ?= i686-w64-mingw32-windres
# Strip stdcall suffixes from PE export names while retaining WINAPI calls.
WOW64_UMD_FLAGS := -static-libgcc -DOSVGPU_WOW64_UMD -Wl,--kill-at
WOW64_BUILD := $(BUILD)/wow64
.PHONY: wddm-umd-wow64
wddm-umd-wow64: $(WOW64_BUILD)/osvgpu-wddm-umd.dll
	$(WDDM_PACKAGE_TOOL) check-umd-exports --wow64 "$<"

$(WOW64_BUILD)/umd-version.obj: $(BUILD)/umd-version.rc Makefile
	mkdir -p $(@D)
	$(WIN32RC) -O coff -i $< -o $@

$(WOW64_BUILD)/osvgpu-wddm-umd.dll: $(UMD_SOURCES) $(UMD_HEADERS) src/um/osvgpu_wow64_draw_receipt.h $(WOW64_BUILD)/umd-version.obj Makefile $(BUILD)/umd-trace.config
	$(call link_wddm_umd,$(WIN32CC),$(WOW64_UMD_FLAGS),$(WOW64_BUILD)/umd-version.obj)

$(BUILD)/nvumd-install-wddm.exe: src/um/install_wddm.c src/um/cuda_env_install.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -DOSVGPU_NVUMD_ENV=1 -o $@ $< -lnewdev -lsetupapi -ladvapi32

$(BUILD)/osvgpu-install-wddm.exe: src/um/install_wddm.c
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -o $@ $< -lnewdev

# Guest-side verifier for the miniport's bounded COPY0 startup trace.
wddm-status: $(BUILD)/osvgpu-wddm-status.exe
wddm-umd-probe: $(BUILD)/osvgpu-umd-probe.exe

$(BUILD)/osvgpu-graphics-clear-test.exe: src/um/osvgpu_graphics_clear_test.c include/osvgpu/escape.h include/osvgpu/umd_protocol.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -idirafter $(SDK_SHARED) -municode -o $@ $<

$(BUILD)/osvgpu-d3d10-clear-test.exe: src/um/osvgpu_d3d10_clear_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/osvgpu-d3d10-sequence-test.exe: src/um/osvgpu_d3d10_clear_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_CLEAR_TEST_FRAMES=32 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/osvgpu-vsync-test.exe: src/um/osvgpu_vsync_test.c include/osvgpu/umd_protocol.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -idirafter $(SDK_SHARED) -municode -o $@ $<

$(BUILD)/osvgpu-display-modes-test.exe: src/um/osvgpu_display_modes_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $<

$(BUILD)/osvgpu-d3d11-surface-test.exe: src/um/osvgpu_d3d11_surface_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -municode -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-format-query.exe: src/um/osvgpu_d3d11_format_query.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/d3d_umd_691.exe: tests/d3d_umd_691.cpp tests/d3d_umd_691_kmt.hpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o $@ $< -ld3d9 -ld3d11 -ldxgi -luser32 -lsetupapi

functional_d3d11_cases := alpha_modes depth_functions stencil_ops instance_stream index_widths \
    generated_mips typed_targets cube_faces constant_updates viewport_rtt
$(addprefix $(BUILD)/test_d3d11_,$(addsuffix .exe,$(functional_d3d11_cases))): $(BUILD)/test_d3d11_%.exe: tests/test_d3d11_%.cpp tests/functional.hpp tests/functional_shaders.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid

$(BUILD)/test_d3d11_array_sample.exe: tests/test_d3d11_array_sample.cpp tests/array_sample_pattern.h tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47

$(BUILD)/osvgpu-d3d11-staging-mip-copy-test.exe: src/um/osvgpu_d3d11_staging_mip_copy_test.cpp src/um/osvgpu_test_adapter.hpp tests/staging_mip_copy_pattern.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-residency-test.exe: src/um/osvgpu_d3d11_residency_test.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-present-srgb-test.exe: src/um/osvgpu_d3d11_present_srgb_test.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ldcomp -ldwmapi -lgdi32

$(BUILD)/osvgpu-dcomp-surface-update-test.exe: src/um/osvgpu_dcomp_surface_update_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -Wl,--no-insert-timestamp -o $@ $< -ld3d11 -ldxgi -ldcomp -ldwmapi -lgdi32

$(BUILD)/osvgpu-dxgi-resize-lifetime-test.exe: src/um/osvgpu_dxgi_resize_lifetime_test.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ldxguid

# ANGLE_INCLUDE points at an ANGLE-compatible EGL/GLES include root.
$(BUILD)/osvgpu-angle-window-test.exe: src/um/osvgpu_angle_window_test.cpp
	test -n "$(ANGLE_INCLUDE)"
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type \
	  -I"$(ANGLE_INCLUDE)" -static -o $@ $< -ldwmapi -lgdi32

$(BUILD)/osvgpu-angle-rgba8-probe.exe: src/um/osvgpu_angle_rgba8_probe.cpp
	test -n "$(ANGLE_INCLUDE)"
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type \
	  -I"$(ANGLE_INCLUDE)" -static -o $@ $<

$(BUILD)/d3d11-0-stream.exe: tests/d3d11-0-stream.cpp tests/d3d11-0-test.hpp tests/d3d10-device-common.hpp $(BUILD)/libnative-harness.a
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< $(BUILD)/libnative-harness.a -ld3d11 -ldxgi -ld3dcompiler_47

$(BUILD)/test_d3d11_compute_square.exe: tests/test_d3d11_compute_square.cpp tests/d3d11-0-test.hpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler_47

$(BUILD)/vidproc_643.exe: tests/vidproc_643.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/dwm_fl11_631.exe: tests/dwm_fl11_631.cpp include/osvgpu/video_retrieval.h src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -luser32

$(BUILD)/test_d3d11_ffmpeg_device.exe: tests/test_d3d11_ffmpeg_device.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -lgdi32 -luser32

$(BUILD)/test_d3d11_1_negotiation.exe: tests/test_d3d11_1_negotiation.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/test_d3d11_stream_output_shader.exe: tests/test_d3d11_stream_output_shader.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler_47

$(BUILD)/test_d3d11_msaa_capture.exe: tests/test_d3d11_msaa_capture.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-rgba8-4x-test.exe: src/um/osvgpu_d3d11_rgba8_4x_test.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_rgba8_4x_shader.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler

# Host software rendering compares cube samples to the Direct3D face projection.
.PHONY: test-cube-sampling
test-cube-sampling: $(BUILD)/test_cube_sampling.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_cube_sampling.exe: tests/test_cube_sampling.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ld3dcompiler_47

$(BUILD)/test_sampler_lod_pixels.exe: tests/test_sampler_lod_pixels.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ld3dcompiler_47

$(BUILD)/test_d3d11_fp16_hdr.exe: tests/test_d3d11_fp16_hdr.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -Wl,--no-insert-timestamp -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47

$(BUILD)/audio_check_622.exe: tests/audio_check_622.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o $@ $< -lole32 -luuid

$(BUILD)/readback-bench.exe: tests/readback-bench.cpp tests/capture-mode.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ldxguid -ldwmapi -lgdi32

$(BUILD)/mode-switch.exe: tests/mode-switch.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ldxguid

$(BUILD)/modes-list.exe: tests/modes-list.c
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -ldxgi -ldxguid

$(BUILD)/wgc-capture.exe: tests/wgc-capture.c tests/capture-pixel.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -ld3d11 -ldxgi -ldxguid -ldwmapi -lgdi32 -lruntimeobject

$(BUILD)/dxgi-dup.exe: tests/dxgi-dup.c tests/capture-pixel.h tests/dxgi-cadence.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -ld3d11 -ldxgi -ldxguid -ldwmapi -lgdi32

$(BUILD)/test_d3d11_dcomp_device.exe: tests/test_d3d11_dcomp_device.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -Wl,--no-insert-timestamp -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47 -ladvapi32

$(BUILD)/osvgpu-d3d11-fp16-test.exe: src/um/osvgpu_d3d11_fp16_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler

$(BUILD)/osvgpu-d3d11-shared-test.exe: src/um/osvgpu_d3d11_shared_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler

$(BUILD)/osvgpu-d3d11-srgb-test.exe: src/um/osvgpu_d3d11_srgb_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler

# H.264 on the vGPU's NVENC engine: the mickys/nvenc encoder sources on the
# OSVGPU escape backend. OSVGPU_NVENC_REFERENCE is a checkout of that
# repository; OSVGPU_NVENC_VENDOR holds the NVIDIA public headers it pins
# (open-gpu-kernel-modules and open-gpu-doc), as its scripts/fetch-vendor.sh does.
OSVGPU_NVENC_REFERENCE ?=
OSVGPU_NVENC_VENDOR ?=
OSVGPU_NVENC_REFERENCE_SOURCES = enc.c h264hdr.c hevchdr.c av1hdr.c av1probs.c
$(BUILD)/osvgpu-nvenc-test.exe: include/osvgpu/video_layout.h src/um/osvgpu_nvenc_test.c src/um/nvenc/osvgpu_nvenc_backend.h src/um/nvenc/osvgpu_nvenc_backend.c src/um/nvenc/osvgpu_nvenc_blocklinear.c src/um/nvenc/osvgpu_h264_verify.c src/um/nvenc/osvgpu_h264_verify.h src/um/nvenc/compat/IOKit/IOKitLib.h include/osvgpu/escape.h include/osvgpu/umd_protocol.h
	test -f "$(OSVGPU_NVENC_REFERENCE)/src/enc.c" -a -f "$(OSVGPU_NVENC_VENDOR)/open-gpu-doc/classes/video/nvenc_drv.h"
	mkdir -p $(BUILD)
	$(WINCC) -std=gnu11 -O2 -Wall -Wno-unused-function -Iinclude -Isrc/um/nvenc/compat \
	  -I"$(OSVGPU_NVENC_REFERENCE)/src" \
	  -I"$(OSVGPU_NVENC_VENDOR)/open-gpu-kernel-modules/src/common/sdk/nvidia/inc" \
	  -I"$(OSVGPU_NVENC_VENDOR)/open-gpu-kernel-modules/src/nvidia/arch/nvalloc/unix/include" \
	  -I"$(OSVGPU_NVENC_VENDOR)/open-gpu-doc/classes/video" \
	  -idirafter "$(SDK_SHARED)" -idirafter "$(WDK_SHARED)" \
	  -o $@ src/um/osvgpu_nvenc_test.c src/um/nvenc/osvgpu_nvenc_backend.c src/um/nvenc/osvgpu_nvenc_blocklinear.c \
	  src/um/nvenc/osvgpu_h264_verify.c -Isrc/um \
	  $(addprefix "$(OSVGPU_NVENC_REFERENCE)/src/",$(OSVGPU_NVENC_REFERENCE_SOURCES)) \
	  -static -lm -lmfplat -lmfuuid -lole32 -luuid

# One API per invocation on the OSVGPU adapter: d3d9, d3d9-readback, d3d9-draw, d3d9-indexed,
# d3d9-blend, d3d9-depth, d3d9-stencil, d3d9-lines, d3d9-colorfill, d3d10, d3d11, d3d12, opengl.
$(BUILD)/osvgpu-api-probe.exe: src/um/osvgpu_api_probe.cpp src/um/osvgpu_d3d9_colorfill_pixels.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< \
	  -ld3d9 -ld3d10 -ld3d11 -ldxgi -lopengl32 -lgdi32 -luser32

# Opt-in x86 qualification probe for the installed WoW64 package.
.PHONY: wow64-probe
wow64-probe: $(BUILD)/wow64/osvgpu-wow64-probe.exe

WIN32CXX ?= i686-w64-mingw32-g++
$(BUILD)/wow64/osvgpu-wow64-probe.exe: src/um/osvgpu_api_probe.cpp src/um/osvgpu_wow64_probe.inc src/um/osvgpu_module_identity.hpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp src/um/osvgpu_wow64_draw_receipt.h
	mkdir -p $(@D)
	$(WIN32CXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	  -static -municode -DOSVGPU_WOW64_PROBE -o $@ $< -ld3d9 -ld3d10 -ldxgi -lbcrypt -luser32

$(BUILD)/osvgpu-d3d11-buffers-test.exe: src/um/osvgpu_d3d11_device_test.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_buffers.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_DEVICE_TEST_BUFFERS=1 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-d2d-test.exe: src/um/osvgpu_d3d11_device_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_DEVICE_TEST_D2D=1 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d11 -ldxgi -ld2d1

$(BUILD)/osvgpu-d2d-scene-test.exe: src/um/osvgpu_d2d_scene_test.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp src/um/osvgpu_d3d11_draw_replay.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -static -O2 -o $@ $< -ld3d11 -ldxgi -ld2d1 -ldwrite

$(BUILD)/osvgpu-d3d11-flags-test.exe: src/um/osvgpu_d3d11_device_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_DEVICE_TEST_EXTENDED_FLAGS=1 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d11-device-test.exe: src/um/osvgpu_d3d11_device_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d11 -ldxgi

$(BUILD)/osvgpu-d3d10-present-test.exe: src/um/osvgpu_d3d10_present_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi -lgdi32 -ldbghelp

$(BUILD)/osvgpu-wddm-status.exe: src/um/wddm_status.c
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -ladvapi32

$(BUILD)/osvgpu-copy-escape.exe: src/um/osvgpu_copy_escape.c include/osvgpu/escape.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -municode -o $@ $< -luuid

$(BUILD)/osvgpu-ringlog.exe: src/um/osvgpu_ringlog.c src/um/osvgpu_ringlog_snapshot.h include/osvgpu/escape.h include/osvgpu/ringlog.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -municode -Wl,--no-insert-timestamp -o $@ $< -lgdi32

$(BUILD)/osvgpu-umd-probe.exe: src/um/osvgpu_umd_probe.c include/osvgpu/umd_protocol.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -municode -o $@ $<

# Standalone public and internal-gate replays using the G03 archives.
SHADER_OWNERSHIP_HEADERS := include/dxmini.h \
  $(addprefix include/osvgpu/,compiler.h draw.h escape.h mip_layout.h shader.h texture.h umd_protocol.h wire.h) \
  $(addprefix src/um/osvgpu_umd_,compiler_loader.inc copy.inc d3d12.inc draw.inc mip.inc pipeline.inc shader.inc states.inc)

$(BUILD)/test_umd_shader_ownership_geometry.exe: SHADER_GEOMETRY_FLAGS = -DOSVGPU_INTERNAL_GEOMETRY_DRAW=1
$(BUILD)/test_umd_shader_ownership.exe $(BUILD)/test_umd_shader_ownership_geometry.exe: tests/test_umd_shader_ownership.c $(SHADER_OWNERSHIP_HEADERS) src/um/osvgpu_umd_stub.c src/um/osvgpu_umd_device_slots.inc src/shader.c src/draw.c src/wire.c Makefile include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/spirv_compute.h include/osvgpu/compiler.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  $(SHADER_GEOMETRY_FLAGS) -o $@ $< src/shader.c src/draw.c src/wire.c -ladvapi32

# CPU-only private tessellation replay with the real UMD shader/draw paths.
$(BUILD)/test_umd_tessellation.exe: tests/test_umd_tessellation.c $(SHADER_OWNERSHIP_HEADERS) $(UMD_HEADERS) src/um/osvgpu_umd_tessellation.inc src/um/osvgpu_umd_stub.c src/um/osvgpu_umd_device_slots.inc src/shader.c src/draw.c src/wire.c Makefile include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DOSVGPU_INTERNAL_D3D11_DDI=1 -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ladvapi32

# Test the WDK adapter ABI through the production DLL export.
D12_PACK_PROGRAMS := d12_pack_clear.exe d12_pack_copy.exe d12_pack_features.exe d12_pack_flip.exe d12_pack_queue.exe

$(addprefix $(BUILD)/,$(D12_PACK_PROGRAMS)): $(BUILD)/%.exe: tests/%.cpp tests/d12_pack.hpp $(BUILD)/libnative-harness.a
	@mkdir -p $(@D)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid

$(BUILD)/test_umd_d3d12_adapter.exe: tests/test_umd_d3d12_adapter.c $(BUILD)/osvgpu-wddm-umd.dll
	$(WINCC) -std=c11 -Wall -Wextra -Werror \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $<

# The same adapter with OSVGPU_INTERNAL_D3D12 on, compiled into the test.
$(BUILD)/test_umd_d3d12_device.exe: tests/test_umd_d3d12_device.c include/osvgpu/interop_backing.h tests/test_umd_d3d12_queue.inc tests/test_umd_d3d12_resource.inc src/um/osvgpu_umd_d3d12.inc src/um/osvgpu_umd_d3d12_device.inc src/um/osvgpu_umd_d3d12_query.inc src/um/osvgpu_umd_d3d12_indirect.inc src/um/osvgpu_umd_d3d12_queue.inc src/um/osvgpu_umd_d3d12_resource.inc src/um/osvgpu_umd_d3d12_target.inc src/um/osvgpu_umd_d3d12_program.inc src/um/osvgpu_umd_d3d12_draw.inc src/um/osvgpu_umd_d3d12_indexed.inc src/um/osvgpu_umd_d3d12_dispatch.inc src/um/osvgpu_umd_d3d12_views.inc src/um/osvgpu_umd_compiler_loader.inc include/osvgpu/umd_protocol.h include/osvgpu/wire.h Makefile src/um/osvgpu_umd_d3d12_texture_copy.inc tests/test_umd_d3d12_linear_resources.inc
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DOSVGPU_INTERNAL_D3D12_COMPUTE_STATE=$(OSVGPU_INTERNAL_D3D12_COMPUTE_STATE) \
	  -DOSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES=$(OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES) \
	  -DOSVGPU_INTERNAL_INTEROP_BACKING=$(OSVGPU_INTERNAL_INTEROP_BACKING) \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/wire.c src/shader.c src/draw.c
# CopyBufferRegion (card #264) and the stand-in GPU's method interpreter.
$(BUILD)/test_umd_d3d12_device.exe: src/um/osvgpu_umd_d3d12_copy.inc tests/standin_methods.inc \
  include/osvgpu/escape.h src/wire.c src/shader.c src/draw.c

# Test the exported D3D9 entry point with mocked runtime adapter callbacks.
$(BUILD)/test_umd_d3d9_caps.exe: tests/test_umd_d3d9_caps.c include/osvgpu/umd_protocol.h $(BUILD)/osvgpu-wddm-umd.dll
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DOSVGPU_INTERNAL_D3D9_SHADER_FRAME=$(strip $(OSVGPU_INTERNAL_D3D9_SHADER_FRAME)) \
	  -DOSVGPU_INTERNAL_D3D9_HAL=$(strip $(OSVGPU_INTERNAL_D3D9_HAL)) \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $<

# The UMD probe's saved copy of the adapter record, from its real callback.
$(BUILD)/test_umd_probe_record.exe: tests/test_umd_probe_record.c src/um/osvgpu_umd_probe.c include/osvgpu/umd_protocol.h
	mkdir -p $(dir $@)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -o $@ $<

# Direct3D adapter open against both forms of the adapter record. With
# --kernel it opens any UMD build against the installed miniport.
$(BUILD)/test_umd_adapter_record.exe: tests/test_umd_adapter_record.c include/osvgpu/umd_protocol.h $(BUILD)/osvgpu-wddm-umd.dll
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< -ldxgi -ldxguid

# rounds supplies an imported, digest-verified CUDA 539.72 toolchain fixture.
CUDA_TEST_INPUTS := nvcuda64.dll nvcubins.bin nvptxjitcompiler64.dll nvvm64.dll
$(addprefix $(BUILD)/,$(CUDA_TEST_INPUTS)): $(BUILD)/%: $(if $(CUDA_FIXTURE_DIR),$(CUDA_FIXTURE_DIR)/%)
	@test -n "$(CUDA_FIXTURE_DIR)" || { echo "Missing imported CUDA 539.72 fixture (CUDA_FIXTURE_DIR)" >&2; exit 1; }
	cp "$(CUDA_FIXTURE_DIR)/$*" "$@"

$(BUILD)/test_cuda_mapping.exe: tests/test_cuda_mapping.c include/osvgpu/nvumd_context.h include/osvgpu/nvumd_alloc.h include/osvgpu/umd_protocol.h
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -idirafter "$(SDK_SHARED)" -o "$@" "$<" -lgdi32

$(BUILD)/test_cuda_compute.exe: tests/test_cuda_compute.c tests/cuda_fixture.h
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $<

# The adapter record NVIDIA's 535-branch libraries ask for (card #594). With
# no arguments it checks the record builder; with --kernel it asks the
# installed miniport for the record.
$(BUILD)/test_nvumd_record.exe: tests/test_nvumd_record.c include/osvgpu/nvumd_record.h include/osvgpu/nvumd_geometry.h include/osvgpu/umd_protocol.h
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -o $@ $<

# The replay checks its draw packets with src/draw.c, so it takes the
# miniport's switches.
$(BUILD)/test_umd_d3d9_context.exe: tests/test_umd_d3d9_context.c include/osvgpu/umd_protocol.h include/osvgpu/texture.h src/um/osvgpu_d3d9_combiner.h include/osvgpu/compiler.h include/osvgpu/shader.h src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) $(BUILD)/osvgpu-wddm-umd.dll
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  $(call feature_defines,$(SYS_FEATURE_SWITCHES)) \
	  -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/draw.c src/wire.c

D3D9_INDEX_TESTS := test_d3d9_set_indices test_d3d9_set_indices_um test_d3d9_draw_indexed_primitive
.PHONY: d3d9-index-tests
d3d9-index-tests: $(addprefix $(BUILD)/,$(addsuffix .exe,$(D3D9_INDEX_TESTS)))

$(addprefix $(BUILD)/,$(addsuffix .exe,$(D3D9_INDEX_TESTS))): $(BUILD)/%.exe: tests/%.c tests/test_umd_d3d9_context.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) Makefile
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -DOSVGPU_INDEX_PROBE=1 \
	  $(call feature_defines,$(filter-out OSVGPU_INTERNAL_D3D9_HAL,$(SYS_FEATURE_SWITCHES))) \
	  -DOSVGPU_INTERNAL_D3D9_HAL=1 -DD3D_UMD_INTERFACE_VERSION=$(strip $(OSVGPU_D3D_UMD_INTERFACE_VERSION)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o "$@" $< tests/test_umd_d3d9_context.c src/draw.c src/wire.c

# CPU-only executable exercising actual UMD callbacks with a mocked RenderCb.
# Standalone SO cases exercise the enabled callbacks. A DLL replay can set
# this to the production STREAM_OUTPUT value to match private resource sizes.
DRAW_TEST_STREAM_OUTPUT ?= 1
$(BUILD)/test_umd_draw.exe: tests/test_umd_draw.c tests/test_umd_so.inc src/um/osvgpu_umd_stub.c src/um/osvgpu_umd_upload_ring.inc src/um/osvgpu_umd_compute.inc src/um/osvgpu_umd_device_slots.inc src/um/osvgpu_umd_d3d12.inc tests/test_umd_geometry.inc tests/test_umd_retire.inc tests/test_umd_upload_ring.inc tests/test_umd_msaa.inc src/um/osvgpu_rgba8_4x_shader.h tests/test_umd_copy.inc tests/test_umd_staging_subresources.inc tests/test_umd_array_sample.inc tests/test_umd_uav_clear.inc tests/array_sample_pattern.h tests/staging_mip_copy_pattern.h tests/test_umd_mip.inc tests/test_umd_card340.inc tests/test_umd_present_order.inc tests/test_umd_blend.inc tests/test_umd_dwm_resources.inc tests/test_umd_hazard.inc include/osvgpu/texture.h src/draw.c src/wire.c $(BUILD)/osvgpu-wddm-umd.dll include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/spirv_compute.h include/osvgpu/compiler.h $(DRAW_INTERNAL_HEADERS)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DOSVGPU_INTERNAL_INTEROP_BACKING=$(strip $(OSVGPU_INTERNAL_INTEROP_BACKING)) \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -DOSVGPU_INTERNAL_STREAM_OUTPUT=$(DRAW_TEST_STREAM_OUTPUT) -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_INTERNAL_RGBA8_4X=1 -DOSVGPU_DDI_TRACE=0 \
	  -DOSVGPU_EXPERIMENTAL_D3D10_1=$(OSVGPU_EXPERIMENTAL_D3D10_1) \
	  -DOSVGPU_INTERNAL_D3D_MSAA_EXTENDED=$(OSVGPU_INTERNAL_D3D_MSAA_EXTENDED) \
	  -DOSVGPU_INTERNAL_BC3_SAMPLE=$(OSVGPU_INTERNAL_BC3_SAMPLE) \
	  -DOSVGPU_INTERNAL_BC1_SRGB_SAMPLE=$(OSVGPU_INTERNAL_BC1_SRGB_SAMPLE) \
	  -DOSVGPU_INTERNAL_D3D9_HAL=$(strip $(OSVGPU_INTERNAL_D3D9_HAL)) \
	  -DOSVGPU_INTERNAL_D3D11_DDI=$(OSVGPU_INTERNAL_D3D11_DDI) -DOSVGPU_INTERNAL_PLANE_VIEWS=$(OSVGPU_INTERNAL_PLANE_VIEWS) \
	  -DOSVGPU_INTERNAL_DESKTOP_DUPLICATION=$(OSVGPU_INTERNAL_DESKTOP_DUPLICATION) \
	  -DOSVGPU_INTERNAL_FP16_CUBE_STORAGE=$(OSVGPU_INTERNAL_FP16_CUBE_STORAGE) \
	  -DOSVGPU_INTERNAL_TILED_RGBA32_1D=$(OSVGPU_INTERNAL_TILED_RGBA32_1D) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ld3dcompiler_47 -ladvapi32

$(BUILD)/osvgpu-d3d10-draw-test.exe: src/um/osvgpu_d3d10_draw_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/osvgpu-d3d10-geometry-probe.exe: src/um/osvgpu_d3d10_geometry_probe.cpp src/um/osvgpu_d3d10_spirv_probe.inc include/osvgpu/compiler.h src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp src/um/osvgpu_module_identity.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -Iinclude -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi -lbcrypt

$(BUILD)/osvgpu-d3d10-raster-test.exe: src/um/osvgpu_d3d10_draw_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_RASTER_MATRIX=1 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/compiler-abi-probe.exe: tools/compiler_abi_probe.c include/osvgpu/compiler.h include/osvgpu/shader.h
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -o $@ $<

$(BUILD)/osvgpu-d3d10-cbuf-test.exe: src/um/osvgpu_d3d10_draw_test.cpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -DOSVGPU_CBUF_MATRIX=1 -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/test_texture: tests/test_texture.c include/osvgpu/texture.h include/osvgpu/escape.h include/osvgpu/draw.h include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h $(BUILD)/host-test-switch.config
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(HOST_TEST_SWITCH) -o $@ tests/test_texture.c

$(BUILD)/osvgpu-d3d10-texture-test.exe: src/um/osvgpu_d3d10_texture_test.cpp src/um/osvgpu_d3d10_mip_probe.inc src/um/osvgpu_d3d10_blend_probe.inc src/um/osvgpu_d3d10_hazard_probe.inc
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -municode -o $@ $< -ld3d10 -ldxgi

$(BUILD)/osvgpu-vertex-id-reference.exe: src/um/osvgpu_vertex_id_reference.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_d3d10_sint16_probe.inc
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -o $@ $< -ld3d10 -ldxgi

$(BUILD)/osvgpu-d3d10-buffer-test.exe: src/um/osvgpu_d3d10_buffer_test.cpp src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(CLANGXX) --target=x86_64-w64-windows-gnu -std=c++17 -Wall -Wextra -Werror \
	  -fno-exceptions -fno-rtti -nostdlib++ -o $@ $< -ld3d10 -ldxgi

OSVGPU_INTERNAL_INTEROP_BACKING ?= 0
$(BUILD)/wgl-interop.config: FORCE
	@mkdir -p "$(@D)"
	@printf '%s\n' '$(OSVGPU_INTERNAL_INTEROP_BACKING)' > "$@.tmp"
	@cmp -s "$@.tmp" "$@" || mv "$@.tmp" "$@"
	@rm -f "$@.tmp"

$(BUILD)/osvgpu-gl-icd.dll: src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS) $(BUILD)/wgl-version.obj $(BUILD)/wgl-interop.config
	mkdir -p $(BUILD)
	# Pin the PE timestamp and preferred base independently of the output path.
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static \
	  -DOSVGPU_INTERNAL_INTEROP_BACKING=$(OSVGPU_INTERNAL_INTEROP_BACKING) \
	  -fno-exceptions -fno-rtti -shared -Wl,--no-insert-timestamp,--image-base,0x2f9940000 -o $@ $< $(BUILD)/wgl-version.obj -ld3d11 -ldxgi -lgdi32

$(BUILD)/gl_probe_690.exe: tests/gl_probe_690.cpp
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o "$@" "$<" -lopengl32 -lgdi32

$(BUILD)/osvgpu-wgl-test.exe: src/um/osvgpu_wgl_test.c
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -lopengl32 -lgdi32

$(BUILD)/osvgpu-wgl-boundary.exe: src/um/osvgpu_wgl_boundary.c src/um/osvgpu_wgl_boundary.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -o $@ $< -lopengl32 -lgdi32

GL_PACK_PROGRAMS := gl_pack_arrays.exe gl_pack_blend.exe gl_pack_depth.exe gl_pack_lighting.exe gl_pack_lists.exe gl_pack_matrix.exe gl_pack_pixels.exe gl_pack_stencil.exe gl_pack_texture.exe gl_pack_triangle.exe

$(addprefix $(BUILD)/,$(GL_PACK_PROGRAMS)): $(BUILD)/%.exe: tests/%.c tests/gl_pack.h
	@mkdir -p $(@D)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -lopengl32 -lgdi32

# Keep WGL files and registration in a separate extension package.
OSVGPU_WGL_PACKAGE_DIR ?= out/osvgpu-wgl

wgl-extension-package: $(BUILD)/osvgpu-gl-icd.dll verify-package-certs src/kmd/osvgpu-wgl.inf
	$(WDDM_PACKAGE_TOOL) check-umd-exports --icd "$<"
	test -x "$(OSVGPU_CATGEN)"
	mkdir -p "$(OSVGPU_WGL_PACKAGE_DIR)"
	cp src/kmd/osvgpu-wgl.inf "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.inf"
	cp "$(OSVGPU_CERT_DER)" "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-test-publisher.cer"
	cp "$(OSVGPU_CA_DER)" "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-test-root.cer"
	rm -f "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-gl-icd.dll" "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat.unsigned" "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat"
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu experimental OpenGL ICD" -in "$(BUILD)/osvgpu-gl-icd.dll" -out "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-gl-icd.dll"
	cd "$(OSVGPU_WGL_PACKAGE_DIR)" && "$(abspath $(OSVGPU_CATGEN))" -o osvgpu-wgl.cat.unsigned -h '$(OSVGPU_HARDWARE_ID)' -O '$(OSVGPU_CAT_OS)' -A '$(OSVGPU_CAT_OS_ATTR)' osvgpu-wgl.inf osvgpu-gl-icd.dll
	$(OSVGPU_SIGN) sign -certs "$(OSVGPU_CERT)" -key "$(OSVGPU_KEY)" -ac "$(OSVGPU_CA_CERT)" -h sha256 -n "osvgpu WGL extension catalog" -in "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat.unsigned" -out "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat"
	rm "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat.unsigned"
	$(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -in "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat"
	$(OSVGPU_SIGN) verify -CAfile "$(OSVGPU_CA_CERT)" -catalog "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-wgl.cat" -in "$(OSVGPU_WGL_PACKAGE_DIR)/osvgpu-gl-icd.dll"

DESKTOP_IDENTITY_LIBS := -ldxgi -luser32 -lsetupapi -lwbemuuid -lole32 -loleaut32

.PHONY: active-display-paths desktop-adapter-identity test-active-display-paths test-desktop-adapter-identity
active-display-paths: $(BUILD)/osvgpu-active-display-paths.exe

desktop-adapter-identity: $(BUILD)/osvgpu-desktop-adapter-identity.exe

$(BUILD)/osvgpu-desktop-adapter-identity.exe: src/um/osvgpu_desktop_adapter_identity.cpp src/um/osvgpu_active_display_paths.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< $(DESKTOP_IDENTITY_LIBS)

test-desktop-adapter-identity: $(BUILD)/test_desktop_adapter_identity.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/dda_capture_675.exe: tests/dda_capture_675.cpp include/osvgpu/wire.h Makefile
	mkdir -p $(@D)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Iinclude -static -Wl,--no-insert-timestamp -o $@ $< -ld3d11 -ldxgi -ldwmapi -lgdi32 -luser32

$(BUILD)/test_desktop_cursor.exe: tests/test_desktop_cursor.cpp include/osvgpu/wire.h Makefile
	mkdir -p $(@D)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Iinclude -static -o $@ $< -ld3d11 -ldxgi -lgdi32 -luser32

$(BUILD)/test_desktop_adapter_identity.exe: tests/test_desktop_adapter_identity.cpp src/um/osvgpu_desktop_adapter_identity.cpp src/um/osvgpu_active_display_paths.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -o $@ $<

test-active-display-paths: $(BUILD)/test_active_display_paths.exe
	python3 tests/test_active_display_paths.py "$(WINDOWS_TEST_RUNNER)" "$<"

$(BUILD)/osvgpu-active-display-paths.exe: src/um/osvgpu_active_display_paths.cpp src/um/osvgpu_active_display_paths.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -luser32

$(BUILD)/test_active_display_paths.exe: tests/test_active_display_paths.cpp src/um/osvgpu_active_display_paths.cpp src/um/osvgpu_active_display_paths.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $<

.PHONY: desktop-paint
desktop-paint: $(BUILD)/osvgpu-desktop-paint.exe

$(BUILD)/osvgpu-desktop-paint.exe: src/um/osvgpu_desktop_paint.c
	@mkdir -p $(dir $@)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -municode -o $@ $< -luser32 -lgdi32

# Production SPIR-V UMD callbacks, with runtime callback doubles.
$(BUILD)/test_umd_spirv.exe: tests/test_umd_spirv.c include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h src/draw.c src/wire.c src/shader.c $(BUILD)/osvgpu-wddm-umd.dll $(DRAW_INTERNAL_HEADERS)
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/draw.c src/wire.c src/shader.c -ld3dcompiler_47 -ladvapi32

# Surface and debug extension checks. These add prerequisites without editing
# the other Vulkan rules' prerequisite lines.
VULKAN_WSI_CHECKS = tests/vulkan_debug_alloc.hpp tests/vulkan_debug_race_checks.hpp tests/vulkan_debug_report_checks.hpp \
  tests/vulkan_wsi_debug_checks.hpp tests/vulkan_unsupported_checks.hpp tests/vulkan_unsupported_commands.inc \
  tests/vulkan_debug_split_label_checks.hpp

$(BUILD)/test_vulkan_wddm.exe: $(VULKAN_WSI_CHECKS) tests/vulkan_wsi_debug_fixture.inc

$(BUILD)/test_vulkan_wsi_debug.exe: tests/test_vulkan_wsi_debug.cpp $(VULKAN_WSI_CHECKS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

# Path containing vulkan/vk_icd.h from the Khronos Vulkan-Headers SDK.
$(BUILD)/vk_icd_692.exe: tests/vk_icd_692.cpp
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -O2 \
	  -idirafter "$(VULKAN_HEADERS)" -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/vulkan-1.dll: FORCE
	@mkdir -p "$(@D)"
	cp "$(OSVGPU_NVUMD_DIR)/vulkan-1-x64.dll" "$@"

VULKAN_HEADERS ?= /usr/include
VULKAN_ICD_SUBGROUP_FLAGS += -DOSVGPU_INTERNAL_SUBGROUP_BASIC=$(OSVGPU_INTERNAL_SUBGROUP_BASIC)
ifeq ($(OSVGPU_INTERNAL_VULKAN_GDI_PRESENT),1)
VULKAN_ICD_PRESENT_FLAGS += -DOSVGPU_INTERNAL_VULKAN_GDI_PRESENT
VULKAN_ICD_PRESENT_LIBS += -ldwmapi
endif
# Parts included by osvgpu_vulkan_icd.cpp.
VULKAN_ICD_PARTS := $(wildcard src/um/vulkan/*) include/osvgpu/wddm_compute_store_profile.h include/osvgpu/spirv_compute.h \
	include/osvgpu/compute_tiles.h include/osvgpu/wddm_compute_tiled_profile.h include/osvgpu/mip_layout.h

VULKAN_ICD_TRIAL_FLAGS += $(if $(filter 1,$(OSVGPU_TRIAL_IDLE_FAULTS)),-DOSVGPU_TRIAL_IDLE_FAULTS)

$(BUILD)/vulkan-idle-faults.config: FORCE
	@mkdir -p "$(BUILD)"
	@printf '%s\n' '$(OSVGPU_TRIAL_IDLE_FAULTS)' > "$@.new"
	@cmp -s "$@.new" "$@" && rm -f "$@.new" || mv -f "$@.new" "$@"

.PHONY: vulkan-icd
vulkan-icd: $(BUILD)/osvgpu-vulkan-icd.dll $(BUILD)/osvgpu-vulkan-x64.json

# Use the same shell arguments for the compiler and its UTF-8 argv record.
vulkan_icd_compile_args = -std=c++17 -Wall -Wextra -Werror -O2 -fno-exceptions -fno-rtti \
	  -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY -Iinclude -idirafter "$(SDK_SHARED)" -idirafter "$(VULKAN_HEADERS)" -shared -static-libgcc -static-libstdc++ -DOSVGPU_VULKAN_TEST_COMPUTE=$(OSVGPU_INTERNAL_SPIRV_COMPUTE) \
	  $(VULKAN_ICD_TRIAL_FLAGS) \
	  $(VULKAN_ICD_SUBGROUP_FLAGS) \
	  $(VULKAN_ICD_PRESENT_FLAGS) \
	  -DOSVGPU_INTERNAL_VULKAN_WIN32_INTEROP=$(OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP) \
	  $(VULKAN_ICD_POINT_FLAGS) \
	  $(VULKAN_ICD_STORAGE_FLAGS) \
	  -Wl,--no-insert-timestamp -o "$(BUILD)/osvgpu-vulkan-icd.dll" src/um/osvgpu_vulkan_icd.cpp -lgdi32 -x c++ src/shader.c -ldxgi -ldxguid $(VULKAN_ICD_PRESENT_LIBS)

$(BUILD)/vulkan-icd-argv.record: FORCE
	@mkdir -p "$(BUILD)"
	@$(WDDM_PACKAGE_TOOL) vulkan-icd-argv --output "$@.new" -- $(vulkan_icd_compile_args)
	@cmp -s "$@.new" "$@" && rm -f "$@.new" || mv -f "$@.new" "$@"

$(BUILD)/vulkan-gdi-present.config: FORCE
	@mkdir -p "$(BUILD)"
	@printf '%s\n' '$(OSVGPU_INTERNAL_VULKAN_GDI_PRESENT)' > "$@.new"
	@cmp -s "$@.new" "$@" && rm -f "$@.new" || mv -f "$@.new" "$@"

$(BUILD)/osvgpu-vulkan-icd.dll: src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c $(BUILD)/kmd-symbols.config $(BUILD)/vulkan-idle-faults.config src/um/vulkan/idle_faults_trial.inc $(BUILD)/vulkan-gdi-present.config $(BUILD)/vulkan-icd-argv.record
	mkdir -p "$(BUILD)"
	$(WINCXX) $(vulkan_icd_compile_args)

$(BUILD)/osvgpu-vulkan-x64.json: src/um/osvgpu-vulkan-x64.json
	mkdir -p "$(BUILD)"
	cp "$<" "$@"

$(BUILD)/test_vulkan_icd.exe: tests/test_vulkan_icd.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp -o "$@" "$<"

# Loader-dispatch qualification build: the same discovery-enabled ICD under a
# separate name, with the runner that drives it through a Vulkan loader.
.PHONY: vulkan-transfer-qualification
vulkan-transfer-qualification: $(BUILD)/osvgpu-vulkan-transfer-qualification-icd.dll $(BUILD)/test_vulkan_transfer_qualification.exe

$(BUILD)/osvgpu-vulkan-transfer-qualification-icd.dll: src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -fno-exceptions -fno-rtti \
	  -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY -Iinclude -idirafter "$(SDK_SHARED)" -idirafter "$(VULKAN_HEADERS)" -shared -static-libgcc -static-libstdc++ \
	  -Wl,--no-insert-timestamp -o "$@" "$<" -lgdi32 -x c++ src/shader.c -ldxgi -ldxguid

$(BUILD)/test_vulkan_transfer_qualification.exe: tests/test_vulkan_transfer_qualification.cpp tests/vulkan_transfer_qualification_logic.hpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_wddm.exe: tests/test_vulkan_wddm.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_DEVICE_MEMORY_REQUIREMENTS_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Exercise the production capability gate without a native adapter.
.PHONY: vulkan-descriptor-bind-points-test
vulkan-descriptor-bind-points-test: $(BUILD)/test_vulkan_descriptor_bind_points.exe $(BUILD)/test_vulkan_descriptor_bind_points_compute.exe

$(BUILD)/test_vulkan_descriptor_bind_points.exe: private descriptor_compute_gate := 0
$(BUILD)/test_vulkan_descriptor_bind_points_compute.exe: private descriptor_compute_gate := 1

$(BUILD)/test_vulkan_descriptor_bind_points.exe $(BUILD)/test_vulkan_descriptor_bind_points_compute.exe: tests/test_vulkan_descriptor_bind_points.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -DOSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY \
	  -DOSVGPU_VULKAN_TEST_COMPUTE=$(descriptor_compute_gate) \
	  -Iinclude -idirafter "$(SDK_SHARED)" -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -x c++ src/shader.c -lgdi32 -ldxgi -ldxguid

$(BUILD)/test_vulkan_wddm_spirv_draw.exe: tests/test_vulkan_wddm_spirv_draw.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_compute_pipeline.exe: tests/test_vulkan_compute_pipeline.cpp tests/vulkan_wddm_pipeline_stubs.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" tests/vulkan_wddm_pipeline_stubs.cpp src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Instance, device, queue, command-buffer and synchronization basics through a
# Vulkan loader on a real adapter; "offline" mode needs no adapter.
.PHONY: vulkan-core-basics
vulkan-core-basics: vulkan-icd $(BUILD)/test_vulkan_core_basics.exe

$(BUILD)/test_vulkan_core_basics.exe: tests/test_vulkan_core_basics.cpp tests/vulkan_pool_lifetime.hpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

# Command pool lifetimes across threads and idle waits with pending work, on
# the ICD linked with controlled WDDM callbacks.
.PHONY: vulkan-core-lifetime-test
vulkan-core-lifetime-test: $(BUILD)/test_vulkan_core_lifetime.exe

$(BUILD)/test_vulkan_core_lifetime.exe: tests/test_vulkan_core_lifetime.cpp tests/vulkan_pool_lifetime.hpp src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# VK_EXT_private_data, deferred host operations and the names a 1.0 device must
# not resolve: a loader program for the target, and a fixture that links the ICD
# with controlled WDDM callbacks.
.PHONY: vulkan-host-objects-test
vulkan-host-objects-test: $(BUILD)/test_vulkan_host_objects.exe $(BUILD)/test_vulkan_host_objects_fixture.exe

$(BUILD)/test_vulkan_host_objects.exe: tests/test_vulkan_host_objects.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_host_objects_fixture.exe: tests/test_vulkan_host_objects.cpp src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Memory, buffer and buffer-transfer commands. The native runner takes a
# Khronos loader and an ICD path; the fixture links the ICD with a fake KMT.
.PHONY: vulkan-memory-test
vulkan-memory-test: $(BUILD)/test_vulkan_memory.exe $(BUILD)/test_vulkan_memory_fixture.exe $(BUILD)/test_vulkan_copy_compat.exe

$(BUILD)/test_vulkan_memory.exe: tests/test_vulkan_memory.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

# The fake KMT's copy engine: this tree's 2D encoder and a model of the
# geometry of miniport 2026.11.27.357.
VULKAN_FAKE_MINIPORT := $(BUILD)/vulkan_fake_miniport.o $(BUILD)/vulkan_fake_wire.o

$(BUILD)/vulkan_fake_miniport.o: tests/vulkan_fake_miniport.c tests/vulkan_fake_miniport.h include/osvgpu/wire.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -c -o "$@" "$<"

$(BUILD)/vulkan_fake_wire.o: src/wire.c include/osvgpu/wire.h include/osvgpu/mip_layout.h include/osvgpu/escape.h $(DRAW_INTERNAL_HEADERS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCC) -std=c11 -O2 -Iinclude -c -o "$@" "$<"

$(BUILD)/test_vulkan_memory_fixture.exe $(BUILD)/test_vulkan_copy_compat.exe: $(BUILD)/%.exe: tests/vulkan_fake_kmt.hpp tests/vulkan_fake_miniport.h $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp src/shader.c $(VULKAN_ICD_PARTS) src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$(VULKAN_FAKE_TEST_SOURCE)" $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

$(BUILD)/test_vulkan_memory_fixture.exe: VULKAN_FAKE_TEST_SOURCE := tests/test_vulkan_memory.cpp
$(BUILD)/test_vulkan_memory_fixture.exe: tests/test_vulkan_memory.cpp
$(BUILD)/test_vulkan_copy_compat.exe: VULKAN_FAKE_TEST_SOURCE := tests/test_vulkan_copy_compat.cpp
$(BUILD)/test_vulkan_copy_compat.exe: tests/test_vulkan_copy_compat.cpp

.PHONY: vulkan-copy-compat-replay
vulkan-copy-compat-replay: $(BUILD)/test_vulkan_copy_compat.exe
	$(WINDOWS_TEST_RUNNER) "$<"

# Event commands, query pools, render area granularity and the synchronization
# names that must not resolve, on a graphics-capable device: a loader program
# for the target, and a fixture that links the ICD with controlled WDDM
# callbacks (it needs vertex.spv, fragment.spv and the shader compiler DLLs
# next to it).
.PHONY: vulkan-events-queries-test
vulkan-events-queries-test: $(BUILD)/test_vulkan_events_queries.exe $(BUILD)/test_vulkan_events_queries_fixture.exe

$(BUILD)/test_vulkan_events_queries.exe: tests/test_vulkan_events_queries.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_events_queries_fixture.exe: tests/test_vulkan_events_queries.cpp src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# The private synchronization2 barrier and event2 recorders, linked with the ICD
# and a fake GPU that finishes packets late. synchronization2 stays unexposed.
.PHONY: vulkan-barrier2-test
vulkan-barrier2-test: $(BUILD)/test_vulkan_barrier2_fixture.exe

$(BUILD)/test_vulkan_barrier2_fixture.exe: tests/test_vulkan_barrier2.cpp tests/test_vulkan_events2.inc tests/test_vulkan_sync2_extension.inc src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# VK_EXT_discard_rectangles, VK_EXT_color_write_enable and the sample mask: a
# loader program for the target, and a fixture that links the ICD with a fake
# GPU. Both need vertex.spv and fragment.spv in the current directory; the
# fixture also needs the shader compiler DLLs next to it.
.PHONY: vulkan-fragment-restriction-test
vulkan-fragment-restriction-test: $(BUILD)/test_vulkan_fragment_restriction.exe $(BUILD)/test_vulkan_fragment_restriction_fixture.exe

$(BUILD)/test_vulkan_fragment_restriction.exe: tests/test_vulkan_fragment_restriction.cpp src/um/vulkan/fragment_restriction.hpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_fragment_restriction_fixture.exe: tests/test_vulkan_fragment_restriction.cpp src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_FRAGMENT_RESTRICTION_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# VK_KHR_copy_commands2, vkCmdClearColorImage and the transfer entry points
# without a valid use. Same native runner and fake KMT arrangement as above.
.PHONY: vulkan-transfer2-test
vulkan-transfer2-test: $(BUILD)/test_vulkan_transfer2.exe $(BUILD)/test_vulkan_transfer2_fixture.exe

$(BUILD)/test_vulkan_transfer2.exe: tests/test_vulkan_transfer2.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_transfer2_fixture.exe: tests/test_vulkan_transfer2.cpp tests/vulkan_fake_kmt.hpp tests/vulkan_fake_miniport.h $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp src/shader.c $(VULKAN_ICD_PARTS) src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# vkCmdClearDepthStencilImage on a native adapter: GPU clear and D16 readback.
.PHONY: vulkan-depth-clear-native-test
vulkan-depth-clear-native-test: $(BUILD)/test_vulkan_depth_clear_native.exe

$(BUILD)/test_vulkan_depth_clear_native.exe: tests/test_vulkan_depth_clear_native.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

# Behaviour of the installed Khronos loader over the installed driver.
.PHONY: vulkan-loader-runtime-native-test
vulkan-loader-runtime-native-test: $(BUILD)/test_vulkan_loader_runtime_native.exe

$(BUILD)/test_vulkan_loader_runtime_native.exe: tests/test_vulkan_loader_runtime_native.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -ladvapi32

# VK_EXT/KHR_calibrated_timestamps: native runner and fake KMT replay.
.PHONY: vulkan-calibrated-timestamps-test
vulkan-calibrated-timestamps-test: $(BUILD)/test_vulkan_calibrated_timestamps.exe $(BUILD)/test_vulkan_calibrated_timestamps_fixture.exe

$(BUILD)/test_vulkan_calibrated_timestamps.exe: tests/test_vulkan_calibrated_timestamps.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_calibrated_timestamps_fixture.exe: tests/test_vulkan_calibrated_timestamps.cpp tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -lgdi32

# vkCmdWriteTimestamp and timestamp queries: native runner and fake KMT replay.
.PHONY: vulkan-timestamp-test
vulkan-timestamp-test: $(BUILD)/test_vulkan_timestamp.exe $(BUILD)/test_vulkan_timestamp_fixture.exe

$(BUILD)/test_vulkan_timestamp.exe: tests/test_vulkan_timestamp.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_timestamp_fixture.exe: tests/test_vulkan_timestamp.cpp tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -lgdi32

# VK_EXT_host_image_copy. Same native runner and fake KMT arrangement as above.
.PHONY: vulkan-host-image-copy-test
vulkan-host-image-copy-test: $(BUILD)/test_vulkan_host_image_copy.exe $(BUILD)/test_vulkan_host_image_copy_fixture.exe

$(BUILD)/test_vulkan_host_image_copy.exe: tests/test_vulkan_host_image_copy.cpp Makefile tests/vulkan_native_probe.hpp tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_host_image_copy_fixture.exe: tests/test_vulkan_host_image_copy.cpp tests/vulkan_fake_kmt.hpp tests/vulkan_fake_miniport.h $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp src/shader.c $(VULKAN_ICD_PARTS) src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" $(VULKAN_FAKE_MINIPORT) src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Linear transfer images in the three UNORM formats, and transfers out of an
# RGBA8 color attachment. Same native runner arrangement as above, with the image
# fake KMT, which accepts attachment allocations.
.PHONY: vulkan-linear-formats-test
vulkan-linear-formats-test: $(BUILD)/test_vulkan_linear_formats.exe $(BUILD)/test_vulkan_linear_formats_fixture.exe

$(BUILD)/test_vulkan_linear_formats.exe: tests/test_vulkan_linear_formats.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a

# The ICD against both forms of the adapter record (24 and 28 bytes).
$(BUILD)/test_vulkan_adapter_record_fixture.exe: tests/test_vulkan_adapter_record.cpp tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -lgdi32

$(BUILD)/test_vulkan_linear_formats_fixture.exe: tests/test_vulkan_linear_formats.cpp tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -lgdi32

# vkCmdClearDepthStencilImage: a fixture that links the ICD with a fake WDDM
# backend. The fake runs the miniport's depth clear encoder from src/draw.c.
.PHONY: vulkan-clear-depth-stencil-test
vulkan-clear-depth-stencil-test: $(BUILD)/test_vulkan_clear_depth_stencil_fixture.exe

CLEAR_DEPTH_ENCODER := $(BUILD)/vulkan_clear_depth_draw.o $(BUILD)/vulkan_fake_wire.o

$(BUILD)/vulkan_clear_depth_draw.o: src/draw.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/mip_layout.h include/osvgpu/umd_protocol.h $(DRAW_INTERNAL_HEADERS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCC) -std=c11 -O2 -Iinclude -DOSVGPU_INTERNAL_SPIRV_SUBMIT=1 -DOSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1 -c -o "$@" "$<"

$(BUILD)/test_vulkan_clear_depth_stencil_fixture.exe: tests/test_vulkan_clear_depth_stencil.cpp $(CLEAR_DEPTH_ENCODER) src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp $(CLEAR_DEPTH_ENCODER) -x c++ src/shader.c -ldxgi -ldxguid

# Native diagnosis helpers: what a loader enumerates, and the discovery probe
# with every KMT call logged.
.PHONY: vulkan-tools
vulkan-tools: $(BUILD)/osvgpu-vulkan-enum.exe $(BUILD)/osvgpu-vulkan-wddm-diag.exe

$(BUILD)/osvgpu-vulkan-enum.exe: src/um/osvgpu_vulkan_enum.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -ldxgi -ldxguid

$(BUILD)/osvgpu-vulkan-wddm-diag.exe: src/um/osvgpu_vulkan_wddm_diag.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-ignored-attributes -O2 -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -lgdi32 -ldxgi -ldxguid

# vkCmdSet* dynamic state recording: a loader program for the target, and three
# fixtures. The stock one keeps the shipped command lookup; the other two also
# advertise the extended dynamic state extensions, on a 1.0 and a 1.3 device.
VULKAN_DYNAMIC_STATE_FIXTURES := $(BUILD)/test_vulkan_dynamic_state_stock_fixture.exe \
  $(BUILD)/test_vulkan_dynamic_state_fixture.exe \
  $(BUILD)/test_vulkan_dynamic_state_core13_fixture.exe

.PHONY: vulkan-dynamic-state-test
vulkan-dynamic-state-test: $(BUILD)/test_vulkan_dynamic_state.exe $(VULKAN_DYNAMIC_STATE_FIXTURES)

$(BUILD)/test_vulkan_dynamic_state.exe: tests/test_vulkan_dynamic_state.cpp src/um/vulkan/dynamic_state.hpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_dynamic_state_fixture.exe: DYNAMIC_STATE_DEFINES := -DOSVGPU_DYNAMIC_STATE_FIXTURE
$(BUILD)/test_vulkan_dynamic_state_core13_fixture.exe: DYNAMIC_STATE_DEFINES := -DOSVGPU_DYNAMIC_STATE_FIXTURE \
  -DOSVGPU_FIXTURE_DEVICE_API_VERSION=VK_API_VERSION_1_3

$(VULKAN_DYNAMIC_STATE_FIXTURES): tests/test_vulkan_dynamic_state.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(DYNAMIC_STATE_DEFINES) -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

.PHONY: vulkan-copy-probe
vulkan-copy-probe: $(BUILD)/osvgpu-vulkan-copy-probe.exe

$(BUILD)/osvgpu-vulkan-copy-probe.exe: src/um/osvgpu_vulkan_copy_probe.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -municode -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" -lgdi32 -ldxgi -ldxguid -lsetupapi -lpsapi -lbcrypt -ladvapi32

# Host-side pipeline object lifetimes: a loader program for the target, and a
# fixture that links the ICD with controlled WDDM callbacks.
.PHONY: vulkan-objects-test
vulkan-objects-test: $(BUILD)/test_vulkan_objects.exe $(BUILD)/test_vulkan_objects_fixture.exe

$(BUILD)/test_vulkan_objects.exe: tests/test_vulkan_objects.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_objects_fixture.exe: tests/test_vulkan_objects.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_OBJECTS_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Cull mode, front face, triangle topology, the vertex binding and
# VK_EXT_extended_dynamic_state: a loader program for the target, a fixture that
# runs every submitted packet through the miniport's encoder, and host tests of
# that encoder's input validation with the raster switch on and off.
VULKAN_RASTER_DEFINES := -DOSVGPU_INTERNAL_SPIRV_SUBMIT=1 -DOSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1

.PHONY: vulkan-raster-state-test vulkan-raster-encoder-test
vulkan-raster-state-test: $(BUILD)/test_vulkan_raster_state.exe $(BUILD)/test_vulkan_raster_state_fixture.exe

# Replay with a complete, prebuilt x64 compiler bundle. Both the shader
# inputs and the compiler DLLs belong beside the fixture executable.
SPIRV_AS ?= spirv-as
VULKAN_FIXTURE_COMPILER_DIR ?=
VULKAN_RASTER_REPLAY := $(abspath $(BUILD))/vulkan-raster-replay
VULKAN_RASTER_SHADERS := vertex fragment push-constant uniform

.PHONY: vulkan-raster-state-replay
vulkan-raster-state-replay: $(BUILD)/test_vulkan_raster_state_fixture.exe $(addprefix $(VULKAN_RASTER_REPLAY)/,$(addsuffix .spv,$(VULKAN_RASTER_SHADERS)))
	@test -n "$(VULKAN_FIXTURE_COMPILER_DIR)" || { echo "Set VULKAN_FIXTURE_COMPILER_DIR to the staged x64 shader compiler bundle" >&2; exit 1; }
	@set -e; for dll in $(OSVGPU_COMPILER_DLLS); do \
	  test -f "$(VULKAN_FIXTURE_COMPILER_DIR)/$$dll" || { echo "Missing compiler bundle file: $(VULKAN_FIXTURE_COMPILER_DIR)/$$dll" >&2; exit 1; }; \
	done; \
	for dll in $(OSVGPU_COMPILER_DLLS); do \
	  cp "$(VULKAN_FIXTURE_COMPILER_DIR)/$$dll" "$(VULKAN_RASTER_REPLAY)/"; \
	done
	cp "$<" "$(VULKAN_RASTER_REPLAY)/"
	cd "$(VULKAN_RASTER_REPLAY)" && $(WINDOWS_TEST_RUNNER) "./$(<F)"
	cd "$(VULKAN_RASTER_REPLAY)" && $(WINDOWS_TEST_RUNNER) "./$(<F)" push-constants
	cd "$(VULKAN_RASTER_REPLAY)" && $(WINDOWS_TEST_RUNNER) "./$(<F)" no-raster-bit
	cd "$(VULKAN_RASTER_REPLAY)" && $(WINDOWS_TEST_RUNNER) "./$(<F)" d24s8-refusal

$(VULKAN_RASTER_REPLAY)/%.spv: tests/spirv/%.spvasm
	@mkdir -p "$(@D)"
	$(SPIRV_AS) --target-env vulkan1.0 -o "$@" "$<"

$(BUILD)/test_vulkan_raster_state.exe: tests/test_vulkan_raster_state.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/raster_draw.o $(BUILD)/raster_wire.o: $(BUILD)/raster_%.o: src/%.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Iinclude $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 -c -o "$@" "$<"

$(BUILD)/test_vulkan_raster_state_fixture.exe: tests/test_vulkan_raster_state.cpp $(BUILD)/raster_draw.o $(BUILD)/raster_wire.o src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(VULKAN_RASTER_DEFINES) \
	  -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 -static -Wl,--no-insert-timestamp -o "$@" "$<" \
	  $(BUILD)/raster_draw.o $(BUILD)/raster_wire.o src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

vulkan-raster-encoder-test: $(BUILD)/test_vulkan_raster_encoder_on $(BUILD)/test_vulkan_raster_encoder_off
	$(BUILD)/test_vulkan_raster_encoder_on
	$(BUILD)/test_vulkan_raster_encoder_off

$(BUILD)/test_vulkan_raster_encoder_on: RASTER_SWITCH := 1
$(BUILD)/test_vulkan_raster_encoder_off: RASTER_SWITCH := 0
$(BUILD)/test_vulkan_raster_encoder_on $(BUILD)/test_vulkan_raster_encoder_off: tests/test_vulkan_raster_encoder.c src/draw.c src/wire.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Iinclude $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=$(RASTER_SWITCH) \
	  -o "$@" src/draw.c src/wire.c tests/test_vulkan_raster_encoder.c

# Rasterizer discard, primitive restart, polygon mode, colour blend and
# VK_EXT_extended_dynamic_state2/3: the same three kinds of test. The loader
# program and the fixture include test_vulkan_raster_state.cpp for the harness.
.PHONY: vulkan-output-state-test vulkan-output-encoder-test
vulkan-output-state-test: $(BUILD)/test_vulkan_output_state.exe $(BUILD)/test_vulkan_output_state_fixture.exe

$(BUILD)/test_vulkan_output_state.exe: tests/test_vulkan_output_state.cpp tests/test_vulkan_raster_state.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_index_type_uint8.exe: tests/test_vulkan_index_type_uint8.cpp tests/test_vulkan_raster_state.cpp tests/vulkan_draw_packet_limits.inc Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_list_restart.exe: tests/test_vulkan_list_restart.cpp tests/test_vulkan_raster_state.cpp tests/vulkan_draw_packet_limits.inc Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_depth_clip_enable.exe: tests/test_vulkan_depth_clip_enable.cpp tests/test_vulkan_raster_state.cpp tests/vulkan_draw_packet_limits.inc Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_depth_clip_control.exe: tests/test_vulkan_depth_clip_control.cpp tests/test_vulkan_raster_state.cpp tests/vulkan_draw_packet_limits.inc Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/output_draw.o $(BUILD)/output_wire.o: $(BUILD)/output_%.o: src/%.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Iinclude $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 -DOSVGPU_INTERNAL_SPIRV_OUTPUT_STATE=1 \
      -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR=1 -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS=1 \
      -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_RGBA8_TARGET=1 -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_16BIT_TARGET=1 -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_32BIT_TARGET=1 -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_PACKED_TARGET=1 -c -o "$@" "$<"

$(BUILD)/test_vulkan_output_state_fixture.exe: tests/test_vulkan_output_state.cpp tests/test_vulkan_raster_state.cpp $(BUILD)/output_draw.o $(BUILD)/output_wire.o src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(VULKAN_RASTER_DEFINES) \
	  -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 -DOSVGPU_INTERNAL_SPIRV_OUTPUT_STATE=1 -static -Wl,--no-insert-timestamp -o "$@" "$<" \
	  $(BUILD)/output_draw.o $(BUILD)/output_wire.o src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# vkCmdNextSubpass and vkCmdSetDepthBias: a loader program that compares pixels
# on the target and a fixture that checks the color target of every packet. Both
# include test_vulkan_raster_state.cpp for the harness.
.PHONY: vulkan-native-subpass-test
vulkan-native-subpass-test: $(BUILD)/test_vulkan_native_subpass.exe $(BUILD)/test_vulkan_native_subpass_fixture.exe

$(BUILD)/test_vulkan_native_subpass.exe: tests/test_vulkan_native_subpass.cpp tests/test_vulkan_raster_state.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_native_subpass_fixture.exe: tests/test_vulkan_native_subpass.cpp tests/test_vulkan_raster_state.cpp $(BUILD)/raster_draw.o $(BUILD)/raster_wire.o src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(VULKAN_RASTER_DEFINES) \
	  -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 -static -Wl,--no-insert-timestamp -o "$@" "$<" \
	  $(BUILD)/raster_draw.o $(BUILD)/raster_wire.o src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Names are raster then output switch: both on, raster only, output without
# raster (which must leave the packet unknown).
OUTPUT_ENCODERS := $(BUILD)/test_vulkan_output_encoder_11 $(BUILD)/test_vulkan_output_encoder_10 $(BUILD)/test_vulkan_output_encoder_01
vulkan-output-encoder-test: $(OUTPUT_ENCODERS)
	$(BUILD)/test_vulkan_output_encoder_11
	$(BUILD)/test_vulkan_output_encoder_10
	$(BUILD)/test_vulkan_output_encoder_01

$(OUTPUT_ENCODERS): $(BUILD)/test_vulkan_output_encoder_%: tests/test_vulkan_output_encoder.c src/draw.c src/wire.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Iinclude $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=$(if $(filter 1%,$*),1,0) \
	  -DOSVGPU_INTERNAL_SPIRV_OUTPUT_STATE=$(if $(filter %1,$*),1,0) \
	  -o "$@" src/draw.c src/wire.c tests/test_vulkan_output_encoder.c

# Commands the shipped ICD must not resolve: unadvertised extensions and core
# 1.1-1.4 names, from a table generated from vk.xml. test_vulkan_transfer_commands
# runs vkCmdPipelineBarrier and vkCmdExecuteCommands on the real transfer queue.
OSVGPU_GEN ?=
VK_REGISTRY ?= /usr/share/vulkan/registry/vk.xml
VULKAN_UNSUPPORTED_TABLE := tests/vulkan_unsupported_table.inc

.PHONY: vulkan-unsupported-table vulkan-unsupported-table-check vulkan-unsupported-test
vulkan-unsupported-table:
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-unsupported "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)

vulkan-unsupported-table-check:
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-unsupported --check "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)

# Catalog absence is generated from the selected registry snapshot and row set.
VK_CATALOG_REGISTRY ?= $(VK_REGISTRY)
VULKAN_CATALOG_TABLE := $(BUILD)/vulkan_catalog_sweep.inc
$(VULKAN_CATALOG_TABLE): nvos/catalog.json tests/vulkan_registry_supplement.xml $(VK_CATALOG_REGISTRY)
	@mkdir -p "$(@D)"
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-catalog-sweep nvos/catalog.json "$(VK_CATALOG_REGISTRY)" tests/vulkan_registry_supplement.xml "$@"

$(BUILD)/test_vulkan_catalog_sweep.exe: tests/test_vulkan_unsupported.cpp tests/vulkan_catalog_sweep.hpp $(VULKAN_CATALOG_TABLE) $(VULKAN_UNSUPPORTED_TABLE) Makefile
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" -I"$(BUILD)" -DOSVGPU_VULKAN_CATALOG_SWEEP \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

vulkan-unsupported-test: $(BUILD)/test_vulkan_unsupported.exe $(BUILD)/test_vulkan_unsupported_fixture.exe

$(BUILD)/test_vulkan_unsupported.exe: tests/test_vulkan_unsupported.cpp $(VULKAN_UNSUPPORTED_TABLE) Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_unsupported_fixture.exe: tests/test_vulkan_unsupported.cpp $(VULKAN_UNSUPPORTED_TABLE) src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Indirect, counted, multi and conditional draws: a loader program for the
# target, and a fixture that runs the ICD's packets on a fake GPU. The fixture
# needs the shader compiler DLLs beside it.
.PHONY: vulkan-draw-indirect-test
vulkan-draw-indirect-test: $(BUILD)/test_vulkan_draw_indirect.exe $(BUILD)/test_vulkan_draw_indirect_fixture.exe

$(BUILD)/test_vulkan_draw_indirect.exe: tests/test_vulkan_draw_indirect.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_draw_indirect_fixture.exe: tests/test_vulkan_draw_indirect.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_DRAW_INDIRECT_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Descriptor commands read back through draws and dispatches: a loader runner and
# the same checks on the ICD with a fake WDDM backend. The fixture needs the
# shader compiler DLLs beside it.
.PHONY: vulkan-descriptor-native-test
vulkan-descriptor-native-test: $(BUILD)/test_vulkan_descriptor_native.exe $(BUILD)/test_vulkan_descriptor_native_fixture.exe

$(BUILD)/test_vulkan_descriptor_native.exe: tests/test_vulkan_descriptor_native.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_descriptor_native_fixture.exe: tests/test_vulkan_descriptor_native.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_DESCRIPTOR_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Loader runner for the guarded transfer queue opener, the miniport's linear Y8
# copy and the QMD completion release. Native only.
.PHONY: vulkan-transfer-native-test
vulkan-transfer-native-test: $(BUILD)/test_vulkan_transfer_native.exe

$(BUILD)/test_vulkan_transfer_native.exe: tests/test_vulkan_transfer_native.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

# vkCmdDispatchIndirect on the ICD with a fake WDDM backend, with the compute
# build gate on and off. Run each with the tests/spirv/compute.spvasm binary.
.PHONY: vulkan-dispatch-indirect-test
vulkan-dispatch-indirect-test: $(BUILD)/test_vulkan_dispatch_indirect_fixture.exe $(BUILD)/test_vulkan_dispatch_indirect_gate0_fixture.exe

$(BUILD)/test_vulkan_dispatch_indirect_fixture.exe: private dispatch_compute_gate := 1
$(BUILD)/test_vulkan_dispatch_indirect_gate0_fixture.exe: private dispatch_compute_gate := 0

$(BUILD)/test_vulkan_dispatch_indirect_fixture.exe $(BUILD)/test_vulkan_dispatch_indirect_gate0_fixture.exe: tests/test_vulkan_dispatch_indirect.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_VULKAN_TEST_COMPUTE=$(dispatch_compute_gate) -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# vkCmdDispatchIndirect, headless surfaces and queue synchronization through
# the loader on a compute-profile miniport; compute.spv in its working directory.
.PHONY: vulkan-compute-sync-native-test
vulkan-compute-sync-native-test: $(BUILD)/test_vulkan_compute_sync_native.exe

$(BUILD)/test_vulkan_compute_sync_native.exe: tests/test_vulkan_compute_sync_native.cpp tests/vulkan_limit_gates.hpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

# Graphics limits checked at the reported values, through the loader; vertex.spv,
# uniform.spv, uniform-range-fragment.spv and uniform-tail-fragment.spv in its
# working directory.
.PHONY: vulkan-limit-values-native-test
vulkan-limit-values-native-test: $(BUILD)/test_vulkan_limit_values_native.exe

$(BUILD)/test_vulkan_limit_values_native.exe: tests/test_vulkan_limit_values_native.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

# maxPushConstantsSize on a graphics adapter: a 128-byte range that the vertex
# and fragment stages both read, through the loader; push-128-vertex.spv and
# push-128-fragment.spv in its working directory.
.PHONY: vulkan-push-constants-native-test
vulkan-push-constants-native-test: $(BUILD)/test_vulkan_push_constants_native.exe

$(BUILD)/test_vulkan_push_constants_native.exe: tests/test_vulkan_push_constants_native.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

# VK_EXT_host_query_reset: a loader program for the target (graphics and
# transfer-only adapters) and a fixture that links the ICD with controlled WDDM
# callbacks.
.PHONY: vulkan-host-query-reset-test
vulkan-host-query-reset-test: $(BUILD)/test_vulkan_host_query_reset.exe $(BUILD)/test_vulkan_host_query_reset_fixture.exe

$(BUILD)/test_vulkan_host_query_reset.exe: tests/test_vulkan_host_query_reset.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_host_query_reset_fixture.exe: tests/test_vulkan_host_query_reset.cpp src/um/osvgpu_vulkan_icd.cpp src/shader.c src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

.PHONY: vulkan-transfer-commands-test
vulkan-transfer-commands-test: $(BUILD)/test_vulkan_transfer_commands.exe

$(BUILD)/test_vulkan_transfer_commands.exe: tests/test_vulkan_transfer_commands.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

# Format queries, image objects, image copies, samplers and view entry points:
# a loader program for the target, and a fixture linked with a CPU copy engine.
.PHONY: vulkan-images-test
vulkan-images-test: $(BUILD)/test_vulkan_images.exe $(BUILD)/test_vulkan_images_fixture.exe

$(BUILD)/test_vulkan_images.exe: tests/test_vulkan_images.cpp tests/vulkan_optimal_image_test.inc Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_images_fixture.exe: tests/test_vulkan_images.cpp tests/vulkan_optimal_image_test.inc tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Debug names on creation chains and label regions that cross command buffers,
# on the fixture ICD. The stub compiler gets its own directory so that it cannot
# be mistaken for the real one.
VULKAN_DEBUG_CHAINS := $(BUILD)/debug-chains/test_vulkan_debug_chains.exe \
  $(BUILD)/debug-chains/osvgpu-shader-compiler.dll

.PHONY: vulkan-debug-chains-test
vulkan-debug-chains-test: $(VULKAN_DEBUG_CHAINS)

$(BUILD)/debug-chains/osvgpu-shader-compiler.dll: tests/vulkan_stub_compiler.cpp include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h Makefile
	mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -shared -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/debug-chains/test_vulkan_debug_chains.exe: tests/test_vulkan_debug_chains.cpp tests/vulkan_debug_split_label_checks.hpp tests/vulkan_debug_alloc.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Command recording tests. The _fixture build links the ICD with controlled WDDM
# callbacks and OSVGPU_RECORDING_FIXTURE, an offline device with a graphics
# queue; the other build goes through a loader to the released ICD.
.PHONY: vulkan-recording-test
vulkan-recording-test: $(BUILD)/test_vulkan_recording.exe $(BUILD)/test_vulkan_recording_fixture.exe

$(BUILD)/test_vulkan_recording.exe: tests/test_vulkan_recording.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_recording_fixture.exe: tests/test_vulkan_recording.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_RECORDING_FIXTURE \
	  -DOSVGPU_RECORDING_TEST_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# VK_EXT_headless_surface: a loader program for the target and a fixture that
# links the ICD with controlled WDDM callbacks.
.PHONY: vulkan-headless-surface-test
vulkan-headless-surface-test: $(BUILD)/test_vulkan_headless_surface.exe $(BUILD)/test_vulkan_headless_surface_fixture.exe

$(BUILD)/test_vulkan_headless_surface.exe: tests/test_vulkan_headless_surface.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" -luser32

$(BUILD)/test_vulkan_headless_surface_fixture.exe: tests/test_vulkan_headless_surface.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -luser32

# Pipeline introspection: executable properties, pipeline and shader module
# identifiers, and pipeline creation cache control. The loader program runs on the
# target (vertex.spv and fragment.spv from tests/spirv/ in its working directory);
# the fixture links the ICD with mocked WDDM callbacks. Both run the real shader
# compiler: pass its path with --compiler=, and for the fixture put it and its
# dependencies beside the program.
.PHONY: vulkan-pipeline-introspection-test
vulkan-pipeline-introspection-test: $(BUILD)/test_vulkan_pipeline_introspection.exe $(BUILD)/test_vulkan_pipeline_introspection_fixture.exe

$(BUILD)/test_vulkan_pipeline_introspection.exe: tests/test_vulkan_pipeline_introspection.cpp include/osvgpu/compiler.h Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_pipeline_introspection_fixture.exe: tests/test_vulkan_pipeline_introspection.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_INTROSPECTION_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Opt-in OpenCL ICD discovery build. Supply private extracted Khronos headers and loader.
OPENCL_CC ?= cc
OPENCL_WINCC ?= x86_64-w64-mingw32-gcc
OPENCL_HEADERS ?=
OPENCL_LOADER ?=
OPENCL_RUN_DIR ?=
OPENCL_FLAGS := -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations

.PHONY: opencl-discovery-preflight opencl-discovery-linux opencl-discovery-windows opencl-discovery-test opencl-unload-linux opencl-unload-windows
opencl-discovery-preflight:
	@set -eu; \
	test -n "$(OPENCL_RUN_DIR)" && test -n "$(OPENCL_HEADERS)" && test -n "$(OPENCL_LOADER)"; \
	case "$(OPENCL_RUN_DIR):$(BUILD)" in /*:/*) ;; *) echo 'Set absolute OPENCL_RUN_DIR and BUILD' >&2; exit 2;; esac; \
	run=$$(realpath -e -- "$(OPENCL_RUN_DIR)"); \
	build=$$(realpath -m -- "$(BUILD)"); \
	case "$$build" in "$$run"/*) ;; *) echo 'BUILD must resolve inside OPENCL_RUN_DIR' >&2; exit 2;; esac; \
	for path in "$(TMPDIR)" "$(TMP)" "$(TEMP)"; do \
	  test -n "$$path"; resolved=$$(realpath -e -- "$$path"); \
	  case "$$resolved" in "$$run"/*) ;; *) echo 'TMPDIR, TMP, TEMP must resolve inside OPENCL_RUN_DIR' >&2; exit 2;; esac; \
	done; \
	headers=$$(realpath -e -- "$(OPENCL_HEADERS)"); \
	loader=$$(realpath -e -- "$(OPENCL_LOADER)"); \
	test -f "$$headers/CL/cl.h" && test -f "$$headers/CL/cl_icd.h" && test -f "$$loader"; \
	printf 'OpenCL outputs: %s\n' "$$build/libosvgpu-opencl.so" "$$build/osvgpu-opencl.dll" "$$build/test_opencl_discovery" "$$build/vendors/osvgpu.icd" "$$run/logs"

opencl-discovery-linux: opencl-discovery-preflight
	mkdir -p "$(BUILD)"
	$(OPENCL_CC) $(OPENCL_FLAGS) -fPIC -fvisibility=hidden -shared -I "$(OPENCL_HEADERS)" -o "$(BUILD)/libosvgpu-opencl.so" src/um/osvgpu_opencl_icd.c
	$(OPENCL_CC) $(OPENCL_FLAGS) -I "$(OPENCL_HEADERS)" -o "$(BUILD)/test_opencl_discovery" tests/test_opencl_discovery.c -ldl

opencl-discovery-windows: opencl-discovery-preflight
	mkdir -p "$(BUILD)"
	$(OPENCL_WINCC) $(OPENCL_FLAGS) -shared -I "$(OPENCL_HEADERS)" -o "$(BUILD)/osvgpu-opencl.dll" src/um/osvgpu_opencl_icd.c

opencl-discovery-test: opencl-discovery-linux
	mkdir -p "$(BUILD)/empty-vendors" "$(BUILD)/vendors" "$(OPENCL_RUN_DIR)/logs"
	printf '%s\n' "$(BUILD)/libosvgpu-opencl.so" > "$(BUILD)/vendors/osvgpu.icd"
	"$(BUILD)/test_opencl_discovery" "$(BUILD)/libosvgpu-opencl.so" direct > "$(OPENCL_RUN_DIR)/logs/direct.log" 2>&1
	OCL_ICD_VENDORS="$(BUILD)/empty-vendors" "$(BUILD)/test_opencl_discovery" "$(OPENCL_LOADER)" empty > "$(OPENCL_RUN_DIR)/logs/public-empty.log" 2>&1
	OCL_ICD_VENDORS="$(BUILD)/vendors" "$(BUILD)/test_opencl_discovery" "$(OPENCL_LOADER)" vendor > "$(OPENCL_RUN_DIR)/logs/public-vendor.log" 2>&1

# Platform compiler hint: public Linux loader and direct Windows DLL fixtures.
# The Windows executable is replayed with a private Wine prefix by the caller.
opencl-unload-linux: opencl-discovery-linux
	$(OPENCL_CC) $(OPENCL_FLAGS) -I "$(OPENCL_HEADERS)" -o "$(BUILD)/test_opencl_unload_compiler" tests/test_opencl_unload_compiler.c -ldl
	mkdir -p "$(BUILD)/vendors" "$(OPENCL_RUN_DIR)/logs"
	printf '%s\n' "$(BUILD)/libosvgpu-opencl.so" > "$(BUILD)/vendors/osvgpu.icd"
	"$(BUILD)/test_opencl_unload_compiler" "$(BUILD)/libosvgpu-opencl.so" direct > "$(OPENCL_RUN_DIR)/logs/unload-direct.log" 2>&1
	OCL_ICD_VENDORS="$(BUILD)/vendors" "$(BUILD)/test_opencl_unload_compiler" "$(OPENCL_LOADER)" loader > "$(OPENCL_RUN_DIR)/logs/unload-loader.log" 2>&1

opencl-unload-windows: opencl-discovery-windows
	$(OPENCL_WINCC) $(OPENCL_FLAGS) -I "$(OPENCL_HEADERS)" -o "$(BUILD)/test_opencl_unload_compiler_win.exe" tests/test_opencl_unload_compiler_win.c

# Compiler-only check of the actual ICD HLSL and constant-buffer layout.
$(BUILD)/production_gl_fragment.h: src/um/osvgpu_gl_icd.cpp
	$(WDDM_PACKAGE_TOOL) gl-fragment --source "$<" --output "$@"

$(BUILD)/test_gl_texlevel_components.exe: tests/test_gl_texlevel_components.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -o "$@" "$<" -ld3d11 -lgdi32 -ldxgi -ldxguid -luser32

$(BUILD)/test_gl_fragment_compile.exe: tests/test_gl_fragment_compile.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS) $(BUILD)/production_gl_fragment.h
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -I$(BUILD) -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

$(BUILD)/test_gl_line_width_state.exe: tests/test_gl_line_width_state.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

$(BUILD)/test_gl_line_width_pixels.exe: tests/test_gl_line_width_pixels.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

# OpenGL 1.1 scalar and component texture upload fixture.
$(BUILD)/test_gl_texture_upload_types.exe: tests/test_gl_texture_upload_types.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32

# Source-included OpenGL 1.1 texture target and pixel qualification fixture.
$(BUILD)/test_gl_texture1d.exe: tests/test_gl_texture1d.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47 -lgdi32 -luser32

$(BUILD)/test_gl_texture1d_pixels.exe: tests/test_gl_texture1d_pixels.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o "$@" "$<" -ld3d11 -lgdi32 -ldxgi -ldxguid -luser32

$(BUILD)/test_gl_copytex_formats.exe: tests/test_gl_copytex_formats.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -static -o "$@" "$<" -ld3d11 -lgdi32 -ldxgi -ldxguid -luser32

.PHONY: test-gl-texgen
test-gl-texgen: $(BUILD)/test_gl_texgen_state.exe $(BUILD)/test_gl_texgen_pixels.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_texgen_state.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_texgen_pixels.exe

$(BUILD)/test_gl_texgen_state.exe: tests/test_gl_texgen_state.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32


$(BUILD)/test_gl_texgen_pixels.exe: tests/test_gl_texgen_pixels.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32

include $(sort $(wildcard mk/host-tests/*.mk))
include mk/check-host-test.mk

# Independent test rules avoid parallel additions at the same Makefile location.
-include $(sort $(wildcard tests/gl_rules/*.mk))
$(BUILD)/wddm.obj: include/osvgpu/nvumd_escape.h
# The same for native test targets: one file each in mk/tests/ (see its README).
-include $(sort $(wildcard mk/tests/*.mk))

# Private loader-dispatch control; never installed as a driver.
$(BUILD)/vulkan-transfer-control-icd.dll: tests/vulkan_transfer_control_icd.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -shared -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp -o "$@" "$<"

# vkCmdCopyQueryPoolResults, buffer markers, memory priority and the NV external
# image format query: a loader program for the target, and a fixture that links
# the ICD with a fake KMT.
.PHONY: vulkan-query-marker-test
vulkan-query-marker-test: $(BUILD)/test_vulkan_query_marker_priority.exe $(BUILD)/test_vulkan_query_marker_priority_fixture.exe

$(BUILD)/test_vulkan_query_marker_priority.exe: tests/test_vulkan_query_marker_priority.cpp Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_query_marker_priority_fixture.exe: tests/test_vulkan_query_marker_priority.cpp tests/vulkan_image_fake_kmt.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_TEST_FAKE_KMT -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid -lgdi32

# Explicit trial tool. It is not staged by the standard driver package.
$(BUILD)/osvgpu-capture-setup-probe.exe: src/um/osvgpu_capture_setup_probe.c include/osvgpu/escape.h include/osvgpu/wire.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -idirafter $(SDK_SHARED) -municode -Wl,--no-insert-timestamp -o $@ $<

TRACE_CORPUS ?= tests/trace-corpus
.PHONY: test-trace-corpus
test-trace-corpus:
	+@python3 -B tests/tools/trace_corpus.py run "$(TRACE_CORPUS)" "$(abspath $(BUILD))" "$(MAKE)" "$(WINDOWS_TEST_RUNNER)"

.PHONY: d3d10-device
d3d10-device: $(BUILD)/d3d10-device.exe

$(BUILD)/d3d10-device.exe: tests/d3d10-device.cpp tests/d3d10-device-common.hpp tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ldxgi -ldxguid -ld3dcompiler_47

d3d10_features := d3d10-geometry d3d10-stream-output d3d10-msaa d3d10-instanced d3d10-indexed-instanced d3d10-array d3d10-cube d3d10-level101 d3d10-coverage d3d10-queries
.PHONY: d3d10-features
d3d10-features: $(addprefix $(BUILD)/,$(addsuffix .exe,$(d3d10_features)))

$(addprefix $(BUILD)/,$(addsuffix .exe,$(d3d10_features))): $(BUILD)/%.exe: tests/%.cpp tests/d3d10-feature.hpp tests/d3d10-device-common.hpp tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ldxgi -ldxguid -ld3dcompiler_47

$(addprefix $(BUILD)/test_gl_core_,$(addsuffix .exe,context shader triangle depth extensions framebuffer indices texture uniforms instanced lit_cube mrt ubo array_shader compat_list timer_blit)): $(BUILD)/test_gl_core_%.exe: tests/test_gl_core_%.c tests/gl_core_probe.h tests/gl_core_quad.h tests/gl_core_scene.h tests/gl_core_round4.h
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -lopengl32 -lgdi32 -luser32

.PHONY: dxgi-swapchain
dxgi-swapchain: $(BUILD)/dxgi-swapchain.exe

$(BUILD)/dxgi-swapchain.exe: tests/dxgi-swapchain.cpp tests/d3d10-device-common.hpp tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ldxguid -ldwmapi -lgdi32


.PHONY: test-gl-icd-fix-regressions
test-gl-icd-fix-regressions: $(BUILD)/test_gl_icd_fix_regressions.exe
	@set -e; for case in vbo-elements tex-clamp-edge tex-border tex-mirror read-bgr \
	  sampler-objects primitive-restart texture-array integer-texelfetch depth-clamp seamless-cube; do \
	  $(WINDOWS_TEST_RUNNER) "$<" --child "$$case"; \
	done

$(BUILD)/test_gl_icd_fix_regressions.exe: tests/gl_suite/icd_regressions.cpp tests/gl_suite/gl_suite.cpp $(wildcard tests/gl_suite/*.inc src/um/osvgpu_gl*.inc) src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -O1 -Wall -Wextra -Werror -Wno-cast-function-type -static -DSUITE_FIXTURE -Isrc/um -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32

GL_PROBE_HEADERS := $(wildcard tests/gl_suite/*.h tests/gl_suite/*.inc)
GL_PROBE_FLAGS := -std=c++17 -O1 -Wall -Wextra -Werror -Wno-cast-function-type -static -Wl,--no-insert-timestamp
GL_FIXTURE_INPUTS := src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)

.PHONY: gl-probes gl-probe-fixtures
gl-probes: $(BUILD)/gl_suite.exe $(BUILD)/gl_window_676.exe
gl-probe-fixtures: $(BUILD)/gl_suite_fixture.exe $(BUILD)/gl_window_676_fixture.exe

$(BUILD)/gl_suite.exe: tests/gl_suite/gl_suite.cpp $(GL_PROBE_HEADERS)
	mkdir -p "$(@D)"
	$(WINCXX) $(GL_PROBE_FLAGS) -o "$@" "$<" -lopengl32 -lgdi32 -luser32

$(BUILD)/gl_window_676.exe: tests/gl_window_676.cpp $(GL_PROBE_HEADERS)
	mkdir -p "$(@D)"
	$(WINCXX) $(GL_PROBE_FLAGS) -o "$@" "$<" -lopengl32 -lgdi32 -luser32

$(BUILD)/gl_suite_fixture.exe: tests/gl_suite/gl_suite.cpp $(GL_PROBE_HEADERS) $(GL_FIXTURE_INPUTS)
	mkdir -p "$(@D)"
	$(WINCXX) $(GL_PROBE_FLAGS) -DSUITE_FIXTURE -Isrc/um -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32

$(BUILD)/gl_window_676_fixture.exe: tests/gl_window_676.cpp $(GL_PROBE_HEADERS) $(GL_FIXTURE_INPUTS)
	mkdir -p "$(@D)"
	$(WINCXX) $(GL_PROBE_FLAGS) -DSUITE_FIXTURE -Isrc/um -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32

$(BUILD)/gl_icd_634.exe: tests/gl_icd_634.c
	mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o "$@" "$<" -lopengl32 -lgdi32 -luser32 -lsetupapi -ladvapi32

$(BUILD)/test_gl_icd_startup.exe: tests/test_gl_icd_startup.c src/um/osvgpu_gl_icd_abi.h
	mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Isrc/um -o "$@" "$<" -lopengl32 -lgdi32 -luser32

.PHONY: test-gl-icd-startup
test-gl-icd-startup: $(BUILD)/test_gl_icd_startup.exe $(BUILD)/osvgpu-gl-icd.dll
	$(WINDOWS_TEST_RUNNER) "$<" "osvgpu-gl-icd.dll"


$(BUILD)/vk_present_632.o: tests/vk_present_632.cpp tests/vk_present_632_inventory.inc tests/vulkan_present_window.hpp src/um/vulkan/present_pixels.hpp
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -O1 -idirafter "$(VULKAN_HEADERS)" -c $< -o $@

$(BUILD)/vk_present_632.exe: $(BUILD)/vk_present_632.o tests/vk_present_632.cpp
	{ echo 'LIBRARY vulkan-1.dll'; echo EXPORTS; x86_64-w64-mingw32-nm -u "$<" | awk '$$NF ~ /^vk[A-Z]/ {print $$NF}'; } > "$(BUILD)/vk_present_632.def"
	x86_64-w64-mingw32-dlltool -d "$(BUILD)/vk_present_632.def" -l "$(BUILD)/libvk_present_632.a"
	$(WINCXX) -static -s -Wl,--no-insert-timestamp "$<" "$(BUILD)/libvk_present_632.a" -lgdi32 -o "$@"

$(BUILD)/sunshine_convert_660.exe: tests/sunshine_convert_660.cpp tests/convert660_shader.h src/um/osvgpu_test_adapter.hpp
	mkdir -p $(BUILD)
	$(WINCXX) -O2 -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ld3dcompiler_47

$(BUILD)/wddm.obj $(BUILD)/draw-wddm.obj $(BUILD)/osvgpu-wddm-umd.dll: include/osvgpu/plane_views.h
$(BUILD)/osvgpu-wddm-umd.dll: src/um/osvgpu_umd_planes.inc
$(BUILD)/d3d11_create_655.exe: tests/d3d11_create_655.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi


$(BUILD)/vk_tri_653.o: tests/vk_tri_653.cpp tests/vk_present_scene.hpp tests/vk653/cube.inc tests/vk653/shaders.inc tests/vulkan_present_window.hpp
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O1 -idirafter "$(VULKAN_HEADERS)" -c "$<" -o "$@"

$(BUILD)/vk_tri_653.exe: $(BUILD)/vk_tri_653.o tests/vk_tri_653.cpp
	{ echo 'LIBRARY vulkan-1.dll'; echo EXPORTS; x86_64-w64-mingw32-nm -u "$<" | awk '$$NF ~ /^vk[A-Z]/ {print $$NF}'; } > "$(BUILD)/vk_tri_653.def"
	x86_64-w64-mingw32-dlltool -d "$(BUILD)/vk_tri_653.def" -l "$(BUILD)/libvk_tri_653.a"
	$(WINCXX) -static -s -Wl,--no-insert-timestamp "$<" "$(BUILD)/libvk_tri_653.a" -lgdi32 -o "$@"

# WGC sharing qualification without the Windows compositor.
.PHONY: test-wgc-shared
test-wgc-shared: $(BUILD)/test_wgc_shared.exe
	$(WINDOWS_TEST_RUNNER) "$<"

$(BUILD)/test_wgc_shared.exe: tests/test_wgc_shared.c $(UMD_SOURCES) $(UMD_HEADERS) src/um/osvgpu_umd_d3d12.inc Makefile $(BUILD)/umd-trace.config
	mkdir -p $(BUILD)
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  $(call feature_defines,$(UMD_FEATURE_SWITCHES)) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/draw.c src/wire.c src/shader.c -ld3dcompiler_47 -ladvapi32

$(BUILD)/vk_cube.o: tests/vk_cube.cpp tests/vk_present_scene.hpp tests/vk653/cube.inc tests/vk653/shaders.inc tests/vulkan_present_window.hpp
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O1 -idirafter "$(VULKAN_HEADERS)" -c "$<" -o "$@"

$(BUILD)/vk_cube.exe: $(BUILD)/vk_cube.o tests/vk_cube.cpp
	{ echo 'LIBRARY vulkan-1.dll'; echo EXPORTS; x86_64-w64-mingw32-nm -u "$<" | awk '$$NF ~ /^vk[A-Z]/ {print $$NF}'; } > "$(BUILD)/vk_cube.def"
	x86_64-w64-mingw32-dlltool -d "$(BUILD)/vk_cube.def" -l "$(BUILD)/libvk_cube.a"
	$(WINCXX) -static -s -Wl,--no-insert-timestamp "$<" "$(BUILD)/libvk_cube.a" -lgdi32 -o "$@"

# Replay the cube through the real ICD and packet encoder with fake KMT.
$(BUILD)/vk_cube_fixture_draw.o: src/draw.c $(DRAW_INTERNAL_HEADERS)
	@mkdir -p "$(@D)"
	$(WINCC) $(CFLAGS) $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =1,$(vk653-clear-switches) SPIRV_SAMPLED)) -c -o "$@" "$<"

$(BUILD)/vk_cube_fixture.exe: tests/vk_cube.cpp tests/vk_cube_fixture.hpp tests/vk_present_scene.hpp tests/vk653/cube_dispatch.inc tests/vk653/cube.inc tests/vk653/shaders.inc tests/vulkan_image_fake_kmt.hpp $(VULKAN_ICD_PARTS) src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c $(BUILD)/vk_cube_fixture_draw.o $(BUILD)/vulkan_fake_wire.o Makefile
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O1 -Iinclude 	  -idirafter "$(SDK_SHARED)" -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE 	  -DOSVGPU_INTERNAL_VULKAN_GDI_PRESENT -static -Wl,--no-insert-timestamp 	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -x none 	  $(BUILD)/vk_cube_fixture_draw.o $(BUILD)/vulkan_fake_wire.o -lgdi32 -ldwmapi -ldxgi -ldxguid

$(BUILD)/display_modes_677.exe: tests/display_modes_677.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -o $@ $< -ldwmapi -lgdi32 -luser32

$(BUILD)/vk_interop.o: tests/vk_interop.cpp tests/vk_interop_d3d11.hpp tests/vk_present_scene.hpp tests/vk653/shaders.inc tests/vk653/cube.inc
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-unused-function -O1 -idirafter "$(VULKAN_HEADERS)" -c "$<" -o "$@"

$(BUILD)/vk_interop.exe: $(BUILD)/vk_interop.o tests/vk_interop.cpp
	{ echo 'LIBRARY vulkan-1.dll'; echo EXPORTS; x86_64-w64-mingw32-nm -u "$<" | awk '$$NF ~ /^vk[A-Z]/ {print $$NF}'; } > "$(BUILD)/vk_interop.def"
	x86_64-w64-mingw32-dlltool -d "$(BUILD)/vk_interop.def" -l "$(BUILD)/libvk_interop.a"
	$(WINCXX) -static -s -Wl,--no-insert-timestamp "$<" "$(BUILD)/libvk_interop.a" -ld3d11 -ldxgi -ldxguid -lgdi32 -o "$@"

$(BUILD)/vk_interop_draw.o: src/draw.c $(DRAW_INTERNAL_HEADERS)
	@mkdir -p "$(@D)"
	$(WINCC) $(CFLAGS) $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =1,$(vk653-clear-switches) SPIRV_SAMPLED VULKAN_WIN32_INTEROP)) -c -o "$@" "$<"

$(BUILD)/vk_interop_fixture.exe: tests/vk_interop.cpp tests/vk_interop_fixture.hpp tests/vk_interop_fixture_dispatch.hpp tests/vk_present_scene.hpp tests/vk653/cube_dispatch.inc tests/vk653/shaders.inc tests/vk653/cube.inc tests/vulkan_image_fake_kmt.hpp $(VULKAN_ICD_PARTS) src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c $(BUILD)/vk_interop_draw.o $(BUILD)/vulkan_fake_wire.o Makefile
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-unused-function -O1 -Iinclude 	  -idirafter "$(SDK_SHARED)" -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE 	  -DOSVGPU_INTERNAL_VULKAN_WIN32_INTEROP=1 -static -Wl,--no-insert-timestamp 	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -x none 	  $(BUILD)/vk_interop_draw.o $(BUILD)/vulkan_fake_wire.o -lgdi32 -ldxgi -ldxguid

$(BUILD)/test_typed_sample_formats.exe: tests/test_typed_sample_formats.cpp
	mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ld3dcompiler_47

$(BUILD)/hdr_mode_686.exe: tests/hdr_mode_686.cpp
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o $@ $< -ld3d11 -ldxgi -ldxguid -luser32

$(BUILD)/gl_dx_interop_687.exe: tests/gl_dx_interop_687.cpp
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -static -o "$@" "$<" -ld3d11 -ldxgi -lopengl32 -lgdi32

$(BUILD)/test_wgl_dx_interop_%.exe: tests/gl_dx_interop_687.cpp src/um/osvgpu_gl_icd.cpp $(GL_ICD_HEADERS)
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static \
	  -fno-exceptions -fno-rtti -DOSVGPU_WGL_DX_FIXTURE -DOSVGPU_INTERNAL_INTEROP_BACKING=$* \
	  -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -lgdi32

$(BUILD)/vk_caps_685.exe: tests/vk_caps_685.cpp tests/vk_caps_685_dump.hpp tests/vk_caps_685_fields.inc tests/vk_caps_685_extension_features.inc src/um/vulkan/descriptor_indexing_features.inc
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -s -Wl,--no-insert-timestamp -o "$@" "$<"
