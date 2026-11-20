# G04 round 29 desktop paint

Round 29 started at `1add953` and used the checksummed round 28 capture,
observer and launcher as historical inputs. All execution in round 29
used a local software reference. The G04 guest and qualification host
were untouched.

## Round 28 Windows observations

On the same boot and interactive console, CCD returned two stable active
paths. Both endpoint identities joined to the corresponding Started PnP
devices and GDI screens.

| Path | Adapter LUID | PCI ID | GDI source and origin |
| --- | --- | --- | --- |
| VGA | `00000000:00006fe8` | `1234:1111` | `\\.\DISPLAY1`, primary 1280×800 at (0,0) |
| OSVGPU | `00000000:00007194` | `10de:26b1` | `\\.\DISPLAY2`, secondary 800×600 at (1280,0) |

For each of the three retained samples, WinForms converted client
(100,70) to screen (1428,141) on DISPLAY2. The hit window was the form HWND
262736, owned by observer PID 1952. The offset from the requested outer
origin (1320,40) to the sampled screen point includes the window chrome.
The requested colors correspond to ARGB `FFFF0000`, `FF00FF00` and
`FF0000FF`. All three one-pixel `CopyFromScreen` reads returned
`FF603D24`. The observer had no paint completion or client pixel record
and produced no VGA color control.

The launcher gave the full console task 105 seconds, including startup,
GDI, CCD, two PnP enumerations and painting. The first sample came 65.7
seconds after the observer's initial UTC stamp. The next two intervals
were 19.8 and 18.2 seconds, despite a nominal 400 ms sleep. The launcher
reported the task still running and stopped it before a fourth sample was
retained. The log contains no call-level timings for those intervals.

The capture establishes OSVGPU desktop routing, ownership of the sampled
point and a constant desktop pixel over three requested colors. HWND
ownership alone cannot establish what the paint handler drew. Paint
completion, desktop capture latency, and physical sink delivery remain
unresolved on Windows.

## Standalone paint probe

Build with `make -C windrivers2 desktop-paint`. The executable accepts an
optional GDI source name and an optional millisecond budget following it.
With no arguments it uses the primary monitor and 5000 ms. A native
comparison can run the same executable separately on the GDI names
joined by the CCD collector, with a separate process watchdog for each
invocation. Exit 0 requires four matching samples, exit 1 denotes
incomplete paint or a failed observation, exit 2 denotes budget expiry,
and exit 3 denotes a setup or argument failure.

The probe forces each frame through `WM_PAINT` on a topmost HWND and
checks that both sample points were in the paint rectangle, the GDI
operations completed and the update region was cleared. A constant
surrounding color checks that the sample lands inside the changing patch.
The probe verifies client-to-screen round-trip and monitor and window
ownership, records the client DC pixel, then pumps messages during the
400 ms desktop settle interval. It compares the desktop DC pixel at the
converted position. It logs raw COLORREF values (`00BBGGRR`) and converts
valid desktop colors to opaque ARGB (`FFRRGGBB`). Mixed channel values
exercise channel ordering and make a one-frame delay visible. A client
DC pixel is evidence from the window DC and can depend on visibility.
Neither DC is a physical sink measurement.

The probe's own deadline starts at process entry, independently of the
inventory commands. Flushed stage logs identify the last operation
started. A synchronous Win32 call can block past the in-process budget
and requires the external watchdog for a hard deadline.

## Software reference

Wine on a private 640×480 Xvfb desktop painted a changing patch at client
(100,70), screen (140,110), with a guard pixel at screen (70,65). In the
sleep-only control, the window DC returned each new color and the desktop
DC intermittently returned the preceding frame. In the controlled
comparison, frames 2 and 4 were stale. A message-pumping wait
recovered all four desktop colors in sequence, `FFCB2943`,
`FF25BF49`, `FF3559D3`, `FFCB2943`, with the guard unchanged.
The default-primary and explicit-name runs both exited 0. The 250 ms run
exited 2 during the settle interval and reached window cleanup. This
demonstrates why the probe must continue servicing its message queue
after paint completion in the software reference. The cause of the
Windows round 28 constant pixel and timeout remains undetermined.
