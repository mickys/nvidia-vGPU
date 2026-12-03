/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include "fakewdk.h"

/* Compile the same driver twice. The test-only function entry hook records
 * calls after the fake kernel has captured the actual DDI registration. */
extern size_t ddi_call_count;
extern BOOLEAN ddi_record_calls;
extern void *ddi_calls[128];

const char *test_ddi_trace_on(void);

#if !OSVGPU_INTERNAL_SHARED_MAP_TRACE
#include <regex.h>

#include "ctest.h"

size_t ddi_call_count;
BOOLEAN ddi_record_calls;
void *ddi_calls[128];

__attribute__((no_instrument_function))
void __cyg_profile_func_enter(void *function, void *caller)
{
    (void)caller;
    if (ddi_record_calls && ddi_call_count < RTL_NUMBER_OF(ddi_calls))
        ddi_calls[ddi_call_count++] = function;
}

__attribute__((no_instrument_function))
void __cyg_profile_func_exit(void *function, void *caller)
{
    (void)function;
    (void)caller;
}
#endif

static BOOLEAN calls_match(const void *const *expected, size_t count)
{
    size_t matched = 0;
    for (size_t i = 0; i < ddi_call_count; ++i) {
        const void *function = ddi_calls[i];
        if (function != osvgpu_wddm_track_dma_begin &&
            function != osvgpu_wddm_track_dma &&
            function != osvgpu_wddm_render_clear &&
            function != osvgpu_wddm_present
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
            && function != osvgpu_wddm_render_traced
#endif
            )
            continue;
        if (matched == count || expected[matched++] != function)
            return FALSE;
    }
    return ddi_call_count < RTL_NUMBER_OF(ddi_calls) && matched == count;
}

#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
const char *test_ddi_trace_on(void)
#else
static const char *test_ddi_trace_off(void)
#endif
{
    static osvgpu_wddm_adapter adapter;
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &device};
    DRIVER_OBJECT object = {0};
    UNICODE_STRING registry = {0};
    fake_reset();
    if (DriverEntry(&object, &registry) != STATUS_SUCCESS)
        return "DriverEntry failed";
    const DRIVER_INITIALIZATION_DATA *table = fake_dxgk_initialization();
    if (!table || table->DxgkDdiRender != osvgpu_wddm_render_tracked)
        return "DriverEntry did not register render_tracked";
    if (table->DxgkDdiPresent != osvgpu_wddm_present_tracked)
        return "DriverEntry did not register present_tracked";

    /* Valid outer context with intentionally incomplete payloads lets the real
     * paths reach the inner functions without creating graphics resources. */
    DXGKARG_RENDER render = {0};
    NTSTATUS (APIENTRY *render_ddi)(HANDLE, INOUT_PDXGKARG_RENDER) = table->DxgkDdiRender;
    ddi_call_count = 0;
    ddi_record_calls = TRUE;
    const NTSTATUS render_status = render_ddi(&context, &render);
    ddi_record_calls = FALSE;
    const void *const render_chain[] = {
        osvgpu_wddm_track_dma_begin,
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
        osvgpu_wddm_render_traced,
#endif
        osvgpu_wddm_render_clear, osvgpu_wddm_track_dma,
    };
    if (render_status != STATUS_INVALID_PARAMETER ||
        !calls_match(render_chain, RTL_NUMBER_OF(render_chain)))
        return "Render did not call the expected DMA-tracking chain";

    ULONG dma = 0;
    DXGKARG_PRESENT present = {.pDmaBuffer = &dma};
    NTSTATUS (APIENTRY *present_ddi)(HANDLE, INOUT_PDXGKARG_PRESENT) = table->DxgkDdiPresent;
    ddi_call_count = 0;
    ddi_record_calls = TRUE;
    const NTSTATUS present_status = present_ddi(&context, &present);
    ddi_record_calls = FALSE;
    const void *const present_chain[] = {
        osvgpu_wddm_track_dma_begin, osvgpu_wddm_present, osvgpu_wddm_track_dma,
    };
    if (present_status != STATUS_INVALID_PARAMETER ||
        !calls_match(present_chain, RTL_NUMBER_OF(present_chain)))
        return "Present did not call the expected DMA-tracking chain";

    ddi_call_count = 0;
    ddi_record_calls = TRUE;
    present.pDmaBuffer = NULL;
    const NTSTATUS no_dma_status = present_ddi(&context, &present);
    ddi_record_calls = FALSE;
    const void *const no_dma_chain[] = {osvgpu_wddm_present};
    if (no_dma_status != STATUS_INVALID_PARAMETER ||
        !calls_match(no_dma_chain, RTL_NUMBER_OF(no_dma_chain)))
        return "Present without DMA did not call Present directly";
    return NULL;
}

#if !OSVGPU_INTERNAL_SHARED_MAP_TRACE
/* A redundant assignment may leave the registered pointer unchanged. Keep
 * the legacy single-assignment check alongside the runtime table checks. */
static void check_single_assignment(const char *entry, const char *pattern)
{
    regex_t expression;
    regmatch_t match;
    CHECK(regcomp(&expression, pattern, REG_EXTENDED) == 0);
    CHECKF(regexec(&expression, entry, 1, &match, 0) == 0, "%s", pattern);
    CHECKF(regexec(&expression, entry + match.rm_eo, 0, NULL, 0) == REG_NOMATCH,
           "duplicate slot assignment matching %s", pattern);
    regfree(&expression);
}

static void test_wddm_ddi_table(void)
{
    const char *failure = test_ddi_trace_off();
    CHECKF(!failure, "trace=0: %s", failure);
    failure = test_ddi_trace_on();
    CHECKF(!failure, "trace=1: %s", failure);

    char *source = ctest_read_file(ctest_path("src/kmd/wddm.c"), NULL);
    char *entry = strstr(source, "\nNTSTATUS NTAPI DriverEntry(");
    CHECK(entry != NULL);
    char *end = strstr(entry, "\n}");
    CHECK(end != NULL);
    *end = '\0';
    check_single_assignment(entry, "\\.DxgkDdiRender[[:space:]]*=");
    check_single_assignment(entry, "\\.DxgkDdiPresent[[:space:]]*=");
    free(source);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{ "test_wddm_ddi_table", test_wddm_ddi_table, 0 }};
    return ctest_main("test_wddm_ddi_table", cases, RTL_NUMBER_OF(cases), argc, argv);
}
#endif
