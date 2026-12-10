/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_KMTRING_H
#define OSVGPU_KMTRING_H

#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Install once on the probe's initial thread, before graphics workers or
 * vendor libraries can call D3DKMT. Hooks live until process exit.
 * Returns the number of entry points installed. */
unsigned kmtring_install(void);

/* Number of completed hooked calls and the newest retained records,
 * printed oldest first. Passing zero to dump prints no records. */
uint64_t kmtring_count(void);
void kmtring_dump_last(size_t count, FILE *out);

/* Optional per-call capture for probes that need payloads. Register before
 * installation. The observer calls original exactly once with the same
 * argument and returns its status and last-error value unchanged. */
typedef LONG (WINAPI *kmtring_original)(void *);
typedef LONG (*kmtring_observer)(const char *name, size_t argument_bytes,
    void *argument, kmtring_original original);
void kmtring_set_observer(kmtring_observer observer);
BOOL kmtring_is_hooked(const char *name);

#ifdef __cplusplus
}
#endif

#endif
