/* SPDX-License-Identifier: MIT */
/* Diagnostic record of the display mode calls and of what the framebuffer copy
 * thread saw (card #240). OSVGPU_DIAGNOSTIC_DISPLAY_LOG builds only; the
 * layout is the DisplayLogTrace registry value, which the copy thread writes
 * when there is something new, at most once a second, and once more as it
 * ends. The first OSVGPU_DISPLAY_LOG_HEAD entries are kept; later ones go
 * round the rest. Writers take no lock, so an entry being written while the
 * value is saved can be half old. */
#define OSVGPU_DISPLAY_LOG_ENTRIES 192u
#define OSVGPU_DISPLAY_LOG_HEAD 128u

#define OSVGPU_DISPLAY_LOG_LOOK 1u       /* the copy's conditions changed */
#define OSVGPU_DISPLAY_LOG_COMMIT 2u     /* arg0 paths, arg1 flags */
#define OSVGPU_DISPLAY_LOG_ADDRESS 3u    /* arg0 segment, arg1 flags */
#define OSVGPU_DISPLAY_LOG_VISIBILITY 4u /* arg0 visible */
#define OSVGPU_DISPLAY_LOG_DESTROY 5u    /* a primary; arg0 it was published */
#define OSVGPU_DISPLAY_LOG_STOP 6u

/* state: what is true after the event. PUBLISHED says a primary is published;
 * READABLE and BGRA are about that primary and are not looked at above
 * DISPATCH_LEVEL (CHECKED says they were). */
#define OSVGPU_DISPLAY_STATE_ACTIVE 1u
#define OSVGPU_DISPLAY_STATE_VISIBLE 2u
#define OSVGPU_DISPLAY_STATE_PUBLISHED 4u
#define OSVGPU_DISPLAY_STATE_READABLE 8u
#define OSVGPU_DISPLAY_STATE_BGRA 16u
#define OSVGPU_DISPLAY_STATE_CHECKED 32u

typedef struct osvgpu_display_log_entry {
    ULONGLONG time_100ns; /* interrupt time */
    ULONG kind, status;
    ULONG arg0, arg1;
    ULONGLONG allocation, address, published;
    ULONG state;
    ULONG nonzero; /* LOOK: sampled dwords of the readable primary, not zero */
} osvgpu_display_log_entry;
C_ASSERT(sizeof(osvgpu_display_log_entry) == 56);

typedef struct osvgpu_display_log {
    ULONG version, entry_bytes, head, capacity;
    volatile LONG count;
    LONG reserved;
    osvgpu_display_log_entry entries[OSVGPU_DISPLAY_LOG_ENTRIES];
} osvgpu_display_log;
