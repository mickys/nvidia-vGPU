# Miniport ring log v1

The file is little-endian. Its 32-byte header is followed by 0 to 64
32-byte records in oldest-to-newest order. The file size is exactly
32 + 32 × count bytes.

| Header offset | Field |
| --- | --- |
| 0 | Eight ASCII bytes `OSVGRING` |
| 8 | Version u32, 1 |
| 12 | Header size u32, 32 |
| 16 | Record size u32, 32 |
| 20 | Count u32 |
| 24 | Last committed sequence u64, zero for an empty ring |

| Record offset | Field |
| --- | --- |
| 0 | Sequence u64 |
| 8 | Interrupt time u64, in 100 ns units since boot |
| 16 | Event ID u32 |
| 20 | Argument A u32 |
| 24 | Argument B u32 |
| 28 | Reserved u32, zero |

The first sequence is 1. Each append replaces the oldest record after 64
records. Sequence and time are sampled under the same lock, using
`KeQueryInterruptTimePrecise`. At u64 exhaustion the next append starts a
new sequence window at 1. The capture has no addresses or payload data.

| ID | Site | A | B |
| --- | --- | --- | --- |
| 1 | StartDevice phase trace | Existing phase (1–12) | NTSTATUS |
| 2 | Stop entry | 1 for post-display ownership release, 0 for StopDevice | 0 |
| 3 | Stop return | 1 for post-display ownership release, 0 for StopDevice | NTSTATUS |
| 4 | SubmitCommand or SubmitCommandVirtual entry with valid top-level arguments | Fence ID | 1 for virtual, 0 for physical |
| 5 | First overdue graphics completion escalation before scheduler notification | Pending fence ID | STATUS_IO_TIMEOUT |
| 6 | Scheduler engine or adapter timeout reset entry | 1 for engine, 0 for adapter | 0 |

## Export

Use `D3DKMTEscape` on the OSvGPU adapter with type
`D3DKMT_ESCAPE_DRIVERPRIVATE`, no hardware-access flag and a zeroed
`osvgpu_ringlog_escape` packet. Initialize its three leading u32 fields to
`OSVGPU_ESCAPE_MAGIC`, `OSVGPU_ESCAPE_VERSION` and 15. The exact packet
size is 2096 bytes. The escape requires `SeTcbPrivilege` in the caller's
token. On success write the header and its counted records starting at
packet offset 16 to the provider's output file. Report `EVENTS <count>`
on stdout. An escape failure is a provider failure under DESIGN §9.4.4.

The escape gives a coherent live snapshot without a registry write on
the hot path. The escape runs at PASSIVE_LEVEL and allocates one fixed-size
nonpaged snapshot before taking the ring lock. It releases the lock before
copying to the caller's private data, and frees the snapshot on success.
Only the header and captured records are written to the file.

## Execution and retention

The ring uses about 2 KiB of static nonpaged image data shared by the
miniport image. It survives adapter stop/start, remove/add and timeout reset
within the same image load. Driver image unload, replacement or reboot
discards it. Export needs a live adapter, including after recovery from a
fault. The stream covers all adapters owned by the image.

Each writer runs at or below DISPATCH_LEVEL. A dedicated spinlock protects
sequence assignment and publication. Fault logging occurs before entering
the interrupt-synchronized callback, never inside it. The ring lock never
takes an adapter lock. Each event costs one acquire/release pair, one clock
sample and one 32-byte record write with no allocation or wait operation.
Snapshot export holds the same lock for at most 64 record copies.
