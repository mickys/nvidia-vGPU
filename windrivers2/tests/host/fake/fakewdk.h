/* SPDX-License-Identifier: MIT */
/* Control interface of the fake kernel (card PT-37). Tests include this after
 * the driver source; the driver itself sees only the fake <ntifs.h> and
 * <dispmprt.h>. Everything here is single-threaded host code: the fake never
 * runs driver code on another thread, it runs DPCs, timers, work items and
 * system threads only when a test asks it to. See tests/host/README.md. */
#ifndef OSVGPU_FAKEWDK_H
#define OSVGPU_FAKEWDK_H

#include <dispmprt.h>

/* ---- Whole-fake state ----------------------------------------------------- */
/* Forget every fake object (pool, registry, timers, faults, RM device) and
 * restart the clock. Pool blocks still live are freed. */
void fake_reset(void);
/* Called on a misuse the real kernel would bug-check on (double acquire,
 * release of a lock not held, wait that can never finish, free of an unknown
 * block). The test framework installs a hook that fails the current case;
 * without one the fake prints the message and aborts. */
extern void (*fake_fatal_hook)(const char *message);
void fake_fatal(const char *format, ...) __attribute__((format(printf, 1, 2), noreturn));

/* ---- Clock ---------------------------------------------------------------- */
/* Time moves only when the driver stalls, sleeps or waits with a timeout, or
 * when a test advances it. The performance counter runs at 10 MHz. */
ULONGLONG fake_clock_100ns(void);
void fake_clock_advance_100ns(ULONGLONG ticks);
/* Run a test callback after advancing time for KeDelayExecutionThread. */
void fake_set_delay_hook(NTSTATUS (*hook)(void));

/* ---- Fault injection ------------------------------------------------------ */
typedef enum fake_fault {
    FAKE_FAULT_POOL,          /* ExAllocatePool2 returns NULL */
    FAKE_FAULT_CONTIGUOUS,    /* MmAllocateContiguousMemory* returns NULL */
    FAKE_FAULT_MDL_PAGES,     /* MmAllocatePagesForMdl* returns NULL */
    FAKE_FAULT_MAP_LOCKED,    /* MmMapLockedPagesSpecifyCache returns NULL */
    FAKE_FAULT_REGISTRY_OPEN, /* ZwCreateKey/ZwOpenKey* fail */
    FAKE_FAULT_REGISTRY_SET,  /* ZwSetValueKey fails */
    FAKE_FAULT_WORK_ITEM,     /* IoAllocateWorkItem returns NULL */
    FAKE_FAULT_TIMER,         /* ExAllocateTimer returns NULL */
    FAKE_FAULT_THREAD,        /* PsCreateSystemThread fails */
    FAKE_FAULT_COUNT
} fake_fault;
/* Fail the nth call of that kind from now on (1 = the next one), once. */
void fake_fault_once(fake_fault fault, unsigned nth);
/* Fail every call of that kind until cleared with fake_fault_clear. */
void fake_fault_always(fake_fault fault);
void fake_fault_clear(fake_fault fault);
/* Calls of that kind since fake_reset. */
unsigned long fake_calls(fake_fault fault);

/* ---- Memory accounting ---------------------------------------------------- */
/* Live pool blocks and contiguous pages; MDL page sets count once each. */
size_t fake_pool_live(void);
size_t fake_contiguous_live(void);
size_t fake_mdl_live(void);
/* Override the physical translation of one address until fake_reset. */
void fake_override_physical_address(PVOID address, LONGLONG value);

/* ---- Locks and IRQL -------------------------------------------------------- */
KIRQL fake_irql(void);
void fake_set_privilege_granted(BOOLEAN granted);
/* Spin locks, fast mutexes and kernel mutexes currently held. */
unsigned fake_locks_held(void);

/* ---- Deferred work ------------------------------------------------------- */
/* Each runs what is queued or due when called, at the IRQL the kernel would
 * use, and returns how many routines ran. */
unsigned fake_run_dpcs(void);
unsigned fake_fire_timers(void);
unsigned fake_run_work_items(void);
/* System threads are recorded, not started. */
unsigned fake_system_threads(void);

/* ---- Registry --------------------------------------------------------------- */
/* Values written under any key, looked up by value name (ASCII). Returns 0 and
 * fills what is not NULL when found; -1 otherwise. */
int fake_registry_value(const char *name, ULONG *type, void *data, ULONG capacity,
                        ULONG *size);
unsigned long fake_registry_writes(void);
unsigned fake_registry_open_handles(void);
unsigned long fake_registry_value_writes(const char *name);
/* Seed a value that ZwQueryValueKey will return. */
void fake_registry_seed(const char *name, ULONG type, const void *data, ULONG size);

/* ---- The RM transport (the host side of the RPC channel) ------------------ */
/* The fake models the vGPU host at the register level: the driver writes the
 * message descriptor into the send page and rings the BAR0 doorbell; the fake
 * decodes the descriptor (guest physical == host virtual in the fake), hands
 * the request to the test's handler, then writes the reply the way the host
 * does: result word, send-ring get, receive-ring put. */
typedef struct fake_rm_request {
    ULONG function, length, sequence;
    uint8_t *message;   /* the message page; payload at +32 */
} fake_rm_request;
typedef enum fake_rm_action {
    FAKE_RM_REPLY,        /* complete with *result (0 = RM success) */
    FAKE_RM_NO_REPLY,     /* consume the request and never answer */
    FAKE_RM_NOT_CONSUMED, /* leave the request in the send ring */
    FAKE_RM_BAD_HEADER,   /* answer with another request's sequence number */
    FAKE_RM_NO_RING_POST, /* write the result, never post the receive ring */
} fake_rm_action;
typedef fake_rm_action (*fake_rm_handler)(void *context, const fake_rm_request *request,
                                          ULONG *result);
typedef struct fake_rm_device {
    PUCHAR bar0;
    SIZE_T bar0_bytes;
    PVOID send_page, recv_page, message_page;
} fake_rm_device;
/* Allocate BAR0 and the three ring pages, and route doorbells to handler. */
void fake_rm_attach(fake_rm_device *device, fake_rm_handler handler, void *context);
void fake_rm_detach(fake_rm_device *device);
unsigned long fake_rm_requests(void);
unsigned long fake_rm_doorbells(void);

/* ---- DXGK ------------------------------------------------------------------ */
/* An interface whose callbacks are the fake's; DeviceHandle is opaque. */
void fake_dxgkrnl_interface(DXGKRNL_INTERFACE *dxgk);
typedef struct fake_dxgk_counts {
    unsigned long notify_interrupt, notify_dpc, queue_dpc, synchronize, etw_events,
        acquire_handle, release_handle;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA last_interrupt;
} fake_dxgk_counts;
const fake_dxgk_counts *fake_dxgk(void);
/* The table DxgkInitialize was given, or NULL. */
const DRIVER_INITIALIZATION_DATA *fake_dxgk_initialization(void);

#endif
