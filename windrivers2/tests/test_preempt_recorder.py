"""Exercise the native append-only recorder with host atomic WDK substitutes."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "src/kmd/wddm.c").read_text()
types = source[source.index("#define OSVGPU_PREEMPT_RECORDS"):source.index("#define OSVGPU_WDDM_DEVICE_TAG")]
writer = source[source.index("/* Interlocked operations supply the release/acquire barriers."):source.index("static VOID osvgpu_wddm_graphics_completion_timer(")]
program = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int32_t LONG;
typedef int64_t LONG64;
typedef uint32_t ULONG;
typedef uint32_t UINT;
typedef uint64_t ULONGLONG;
typedef void VOID;
#define DECLSPEC_ALIGN(x) __attribute__((aligned(x)))
#define InterlockedCompareExchange(p,v,e) __sync_val_compare_and_swap((p),(e),(v))
#define InterlockedExchange(p,v) __sync_lock_test_and_set((p),(v))
#define KeQueryPerformanceCounter(p) ((struct { int64_t QuadPart; }){123})
#define KeGetCurrentIrql() 3
'''
program += types
program += r'''
typedef struct { osvgpu_preempt_capture preempt_capture; } osvgpu_wddm_adapter;
'''
program += writer
program += r'''
static void *produce(void *p) {
    osvgpu_wddm_adapter *a = p;
    for (unsigned i=0; i<512; ++i)
        osvgpu_wddm_preempt_event(a, OSVGPU_PRE_ACCEPT, i+1, i+1, 77, 0, 0);
    return NULL;
}
int main(void) {
    static osvgpu_wddm_adapter a;
    pthread_t t[4];
    a.preempt_capture.enabled = 1;
    for (int i=0; i<4; ++i) assert(!pthread_create(&t[i], NULL, produce, &a));
    for (int i=0; i<4; ++i) assert(!pthread_join(t[i], NULL));
    assert(a.preempt_capture.next_index == OSVGPU_PREEMPT_RECORDS);
    assert(a.preempt_capture.overflow);
    for (unsigned i=0; i<OSVGPU_PREEMPT_RECORDS; ++i) {
        osvgpu_preempt_record *r = &a.preempt_capture.records[i];
        assert(InterlockedCompareExchange(&r->state,0,0) == 2);
        assert(r->sequence == i+1 && r->completed_fence == 77);
        assert(r->request_fence == r->request_generation);
    }
    puts("recorder: bounded concurrent publication and stop-on-full passed");
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "recorder.c"
    path.write_text(program)
    binary = path.with_suffix("")
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) +
                   ["-std=c11", "-pthread", "-Wall", "-Wextra", "-Werror",
                    str(path), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True)
