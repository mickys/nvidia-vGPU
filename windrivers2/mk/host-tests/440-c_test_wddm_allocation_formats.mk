ALLOCATION_TEST_MK := mk/host-tests/440-c_test_wddm_allocation_formats.mk
ALLOCATION_COMPILE = $(CC) -std=gnu11 -Wall -Wextra -Werror -UNDEBUG -Iinclude -Itests/host -I$(BUILD)/fake-wdk -MMD -MP -c -o $@ $<

# Keep the driver's full create and backing functions. Observe the legacy
# pre-MDL checkpoint and PTE kind without depending on hardware allocation.
$(BUILD)/fake-wdk/allocation-miniport.inc: src/kmd/wddm.c $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed -e '/^static NTSTATUS osvgpu_wddm_allocate_gpu_backing($$/i #include "allocation-observe.h"' \
	    -e '/^    \/\* Function 52 reserves/i\    observed_kind = memory.format;\n    observed_alignment = va_alignment;' \
	    -e '/^            MmProbeAndLockPages(backing_mdl, UserMode, IoModifyAccess);/i\            ++observed_user_probes;' \
	    -e '/placeholder pages until the aperture map/a\    if (checking_admission)\n        return owns_backing_pages ? driver_pages : user_pages;' $< > $@

# The paging ownership model injects host outcomes and tracks PFN locks at
# every release. Compile the production callbacks directly into that model.
$(BUILD)/fake-wdk/allocation-paging.inc: src/kmd/wddm.c $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed -n -e '/^static VOID osvgpu_wddm_release_allocation_backing($$/{ N; /);$$/d; :body; p; n; /^}/!b body; p; }' 	       -e '/^\/\* Section-backed primaries must use VidMm/,/^typedef struct osvgpu_wddm_fence_report_context/{ /^typedef struct osvgpu_wddm_fence_report_context/!p; }' $< > $@

# Compile the residency assignments with GPU-MMU enabled, including in the default profile.
$(BUILD)/fake-wdk/allocation-residency.inc: src/kmd/wddm.c $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed -n '/^    allocation_info->FlagsWddm2.Value = 0;/,/^    if (args->Flags.Resource \&\& !allocation->is_standard/{ /^    if (args->Flags.Resource/!p; }' $< > $@

$(BUILD)/fake-wdk/allocation-upload.inc: src/um/osvgpu_umd_shader.inc $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed -n '/^#define OSVGPU_QUALIFY_PROGRAM_MAGIC/,/^static HRESULT osvgpu_upload_qualification_program/{ /^static HRESULT osvgpu_upload_qualification_program/!p; }' $< > $@
$(BUILD)/fake-wdk/allocation-geometry.inc: src/um/osvgpu_umd_draw.inc $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed -n '/^    osvgpu_umd_shader \*gs = device->shaders\[OSVGPU_SHADER_GEOMETRY\];/,/^    if(FAILED(vs->native_status)/{ /^    if(FAILED(vs->native_status)/!p; }' $< > $@
$(BUILD)/fake-wdk/allocation-program-body.inc: tests/test_wddm_program_storage.inc $(ALLOCATION_TEST_MK)
	mkdir -p $(BUILD)/fake-wdk
	sed '/^int main(void)/,$$d' $< > $@

ALLOCATION_VARIANTS := base optional backing render large
ALLOCATION_MATRIX_SWITCHES := RG32_ARRAY_STORAGE BC1_SRGB_SAMPLE BC1_SRGB_MIP_SAMPLE BGRA_SRGB_ARRAY RGBA8_4X
# The format matrix compiles the miniport in its legacy, GPU-MMU-off mode.
ALLOCATION_GPUMMU_DEPENDENTS := COMPUTE_BIND NVUMD_SUBMIT NVUMD_SUBMIT_GUARD NVUMD_CONNECTIONS VIRTUAL_FAULTS
ALLOCATION_FIXED_SWITCHES := $(ALLOCATION_GPUMMU_DEPENDENTS) GPUMMU LARGE_IMAGE_BACKING LARGE_RENDER_TARGET
# Use the legacy header defaults (zero) for optional flags in the size matrix.
ALLOCATION_CFLAGS = $(filter-out $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =%,$(ALLOCATION_MATRIX_SWITCHES) $(ALLOCATION_FIXED_SWITCHES))) -DOSVGPU_EXPERIMENTAL_CLEAR_REFERENCE=% -DOSVGPU_DIAGNOSTIC_NVESC_DISCOVER=%,$(FAKE_WDK_CFLAGS)) \
	$(addprefix -UOSVGPU_INTERNAL_,$(ALLOCATION_MATRIX_SWITCHES)) \
	-Isrc/kmd -I$(BUILD)/fake-wdk -UNDEBUG -DOSVGPU_DIAGNOSTIC_NVESC_DISCOVER=0 $(foreach switch,$(ALLOCATION_GPUMMU_DEPENDENTS),-DOSVGPU_INTERNAL_$(switch)=0) -DOSVGPU_INTERNAL_GPUMMU=0 -DOSVGPU_EXPERIMENTAL_CLEAR_REFERENCE=0
allocation-opt = $(foreach switch,$(ALLOCATION_MATRIX_SWITCHES),-DOSVGPU_INTERNAL_$(switch)=$(1))
allocation-base = $(call allocation-opt,0)
allocation-optional = $(call allocation-opt,1)
allocation-backing = $(allocation-base) -DOSVGPU_INTERNAL_LARGE_IMAGE_BACKING=1
allocation-render = $(allocation-base) -DOSVGPU_INTERNAL_LARGE_RENDER_TARGET=1
allocation-large = $(allocation-backing) -DOSVGPU_INTERNAL_LARGE_RENDER_TARGET=1

$(addprefix $(BUILD)/fake-wdk/allocation-formats-,$(addsuffix .o,$(ALLOCATION_VARIANTS))): 	$(BUILD)/fake-wdk/allocation-formats-%.o: tests/host/allocation-formats.c 		$(BUILD)/fake-wdk/allocation-miniport.inc $(BUILD)/fake-wdk/allocation-upload.inc $(BUILD)/fake-wdk/switch.config $(ALLOCATION_TEST_MK)
	$(CC) $(ALLOCATION_CFLAGS) $(allocation-$*) 		-DDriverEntry=allocation_driver_entry_$* 		-Dosvgpu_wddm_prepare_texture_backing=allocation_prepare_texture_backing_$* 		-Dosvgpu_wddm_stage_grass_texture_pool=allocation_stage_grass_texture_pool_$* 		-Dclassify_program=classify_program_$* \
		-Dallocation_formats_case=allocation_formats_case_$* 		-Drender_target_case=render_target_case_$* 		-Dallocation_backing_case=allocation_backing_case_$* -MMD -MP -c -o $@ $<

$(BUILD)/fake-wdk/allocation-residency.o: tests/host/allocation-residency.c $(BUILD)/fake-wdk/allocation-residency.inc
	$(CC) $(ALLOCATION_CFLAGS) -UOSVGPU_INTERNAL_GPUMMU -DOSVGPU_INTERNAL_GPUMMU=1 -MMD -MP -c -o $@ $<

$(BUILD)/fake-wdk/allocation-paging.o: tests/host/allocation-paging.c $(BUILD)/fake-wdk/allocation-paging.inc
	$(ALLOCATION_COMPILE)
allocation-program-deps := $(addprefix $(BUILD)/fake-wdk/,allocation-upload.inc allocation-geometry.inc allocation-program-body.inc)
$(BUILD)/fake-wdk/allocation-program.o: tests/host/allocation-program.c $(allocation-program-deps)
	$(ALLOCATION_COMPILE)
$(BUILD)/fake-wdk/allocation-triangle.o: tests/host/allocation-program.c $(allocation-program-deps)
	$(ALLOCATION_COMPILE) -DVERIFIED_TRIANGLE -Dallocation_program_case=verified_triangle_case
$(BUILD)/fake-wdk/allocation-shader.o: src/shader.c | $(BUILD)/fake-wdk/allocation-program-body.inc
	$(ALLOCATION_COMPILE)
$(BUILD)/fake-wdk/test_wddm_allocation_formats.o: tests/host/test_wddm_allocation_formats.c $(BUILD)/fake-wdk/switch.config
	$(ALLOCATION_COMPILE)

$(BUILD)/c_test_wddm_allocation_formats: $(BUILD)/fake-wdk/test_wddm_allocation_formats.o 		$(addprefix $(BUILD)/fake-wdk/allocation-formats-,$(addsuffix .o,$(ALLOCATION_VARIANTS))) 		$(addprefix $(BUILD)/fake-wdk/,allocation-paging.o allocation-residency.o allocation-program.o allocation-triangle.o allocation-shader.o) 		$(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_wddm_allocation_formats
HOST_TEST_CASES += c_test_wddm_allocation_formats
C_HOST_TEST_CASES += c_test_wddm_allocation_formats
host-test-c_test_wddm_allocation_formats = $(BUILD)/c_test_wddm_allocation_formats
