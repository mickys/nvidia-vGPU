# RPC reply-ring exhaustion

The `.213` allocation snapshot stopped at send put/get `0xFF8`, with a
pending function 14 request, sequence `0x11E7`. The retained-send builder
rejected its final slot. Allowing modulo wrap in `.214` still left the host
consumer at `0xFF8`. Advancing beyond the page in `.215` produced the host
error `Send ring get(0x1ff)/put(0x200) indexes out-of-range`.

Inspection of the deployed `libnvidia-vgpu.so.535.309.01` explains both
failures. Its SHA-256 is
`a9e2ca850cbbce29939a9ff044d966796ac87de8544ea975093ca2c6606bf44e`.
Ghidra identifies the consumer as `_nv007409vgpu`, entry `0x261750`.
The code at `0x26193f`–`0x26194d` calculates the next receive producer
index modulo the receive capacity and returns when it equals receive get.
This capacity check occurs before processing the next send request.
Send get and receive put also advance modulo their capacities.

The KMD polled RPC results directly in message memory but never acknowledged
the corresponding receive entries. Its reply ring therefore filled after
511 replies, independently of how the send producer advanced.

Candidate `.216` restores circular send indices and acknowledges replies in
the in-page receive get field. It waits for both send consumption and
receive publication after validating the message response. The wait avoids
acknowledging before the host publishes its descriptor and producer index.
The same handshake covers the initial guest-info exchange. Runtime validation
is recorded in `PLAN.md`; this analysis alone does not prove the fix works.

The local analysis snapshot is
`build/host-transport/host-ring-analysis.json`; raw binaries and analysis stay
in the ignored build directory. No host code or service was modified.
