# D3D12 queues, command lists and submission, first piece (card #28), 2026-11-30

**Offline only. None of this has run under Windows or on a GPU.** It is behind
`OSVGPU_INTERNAL_D3D12` (default 0). A queue also needs a miniport built with
`OSVGPU_INTERNAL_GPUMMU` (default 0). No miniport or shared header changed. The
code is `src/um/osvgpu_umd_d3d12_queue.inc`.

It replaces two statements of the
[device creation note](d3d12-device-step-20261130.md) for a build from this tree:
a command queue and a command list can now be asked for, and the runtime's
command pool is now an object that keeps nothing. That note's native results
are for its own trials, from before this change.

## What there is

- **Queues:** direct queues (3D, with or without compute and copy) and copy
  queues. A queue is one context made with `pfnCreateContextVirtualCb`, one
  paging queue and its own command buffers. Compute, video and paging queues,
  global realtime priority, other nodes and scheduling groups are refused with
  `E_OUTOFMEMORY`.
- **Command buffers:** 132 KiB each (eight 16 KiB slots and one page) of the
  process's own pages, made into a buffer allocation like those of the other
  user-mode drivers, mapped with `pfnMapGpuVirtualAddressCb` and made resident.
  Pending paging operations are waited for. By the miniport's code it marks such
  an allocation `ExistingSysMem`, which tells VidMm to use those pages.
- **Pools, recorders and lists:** direct lists only. A list records into its
  own memory; pools and recorders keep nothing. A list is made closed and
  records between `Reset` and `Close`.
- **Commands:** `WriteBufferImmediate` only, each write as a host semaphore
  release that waits for idle (all three modes), at most 818 writes in a list.
  `SetMarker` records nothing. **Apart from these two, `Reset` and `Close`,
  every command list function fails its list** through `pfnSetCommandListErrorCb`: no clear, copy, barrier, draw or
  dispatch can be recorded and appear to work.
- **Submission:** `ExecuteCommandLists` copies each list into a free slot, adds
  a release of the submission's number and submits the slot with
  `pfnSubmitCommandCb`, one submission per list. An empty list is submitted as
  that release alone, so no submission has length zero.
- **Slots:** with none free the queue makes another buffer, up to 32 (256
  submissions not yet released). It does this because a queue may be waiting
  for a fence that the application signals only after submitting more; a driver
  that waited for a slot there would stop the thread that has to signal.
- **Fences:** the driver's `Signal` and `Wait` set `PhysicalAdapterMask` to 1
  and do nothing else, and fence creation is still the call that makes nothing:
  **no driver code orders or completes a fence.** The design relies on the
  runtime doing that: card #27 found its fence to be a monitored fence it gets
  from the kernel, and I take it to signal and wait on the queue's context, with
  CPU waits its own. The signals, waits and CPU waits have not been seen.
- **Device removed:** reported once with `pfnSetErrorCb`
  (`D3DDDIERR_DEVICEREMOVED`) when a submission is refused, when a list that is
  not closed and unfailed is executed, or when the GPU does not release in time.
  Nothing more is submitted after it.

## Waits

Each wait gives up after 10 s (the miniport reports a packet after 5 s):

- a paging operation while a buffer is made;
- a slot, only when the queue has 32 buffers in use or cannot make another;
- a destroyed queue's outstanding submissions (not waited for once the device
  has been reported removed).

Where the GPU may still be reading, a destroyed queue destroys its context but
leaves its buffers mapped, allocated and committed. That Windows takes them back
with the device is expected, not shown.

**Two legal D3D12 uses can still end in device removal:** a 257th submission
while a queue waits for a fence that has not been signalled blocks the caller
for 10 s and then removes the device, and so does destroying a queue whose work
waits that long.

## Offline test

`test_umd_d3d12_device` compiles the switched-on sources into the test and calls
them against a mock runtime (`tests/test_umd_d3d12_queue.inc`). A stand-in GPU
reaches memory only through the addresses the mock's mapping call handed out,
reads a submission when it runs it, and accepts only host semaphore releases that
wait for idle. The test covers: queue kinds, a failure of each runtime callback
in queue creation (also a pending paging operation that never ends, and a mapped
address of zero or above 40 bits), pending paging; three lists in one call with an empty one between and
order visible in the result; 20 submissions before the GPU starts, and reuse of
those buffers; 40 submissions on a GPU that runs behind a queue that can get no
second buffer, and destroy waiting for it; a stopped GPU at the 257th submission
and at destroy; a refused submission; and list errors and capacity.

The mock checks the allocation description and the command range by the rules in
this tree's miniport. It is not the miniport, and it is not the D3D12 runtime.

## Not shown, and what a guest run has to settle

- Whether the real runtime fills the callbacks used here: contexts, paging
  queues and allocations through the D3D12 core callbacks; mapping, residency,
  unmapping and submission through the `D3DDDI` ones. This follows the WDK
  header's types.
- Whether the runtime creates lists closed and calls `Reset` before recording,
  and whether it calls any other list function on an ordinary list. If it does,
  that list fails, an empty one included.
- Whether it accepts `E_OUTOFMEMORY` as a list's error.
- Whether device creation still works with queue, pool and list calls answered.
- A virtual context: none has been made on a guest. The one attempt on record
  (card #167) was refused, before card #182's mapping fix; the native pass of
  virtual submission (card #175) has not run.
- That the GPU reads and writes the command buffer's pages through VidMm's
  address, and that fence values advance behind these submissions.
- A write the application can read back: through D3D12 it gets a GPU address
  only from a resource, and there are none yet (card #29). Until then a guest
  can show queue creation, empty lists and fences.

**The card's "Done when" is not met:** there is no native run and no clear.
Clears, resource state tracking and barriers need card #29's resources. Compute
queues, bundles, copy commands and command memory that belongs to the
application's allocator are not started.
