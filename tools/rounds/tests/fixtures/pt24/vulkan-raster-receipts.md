# PT-24-9 legacy native Vulkan receipts

Paths are relative to `tmp/qualification-queue/goal3.5/`. These verbatim
excerpts from archived legacy native invocations establish the recorded
outcomes on the indicated trials. The current profile, invocation, session,
and deadline still need paired c04 qualification.

## EXT byte indices

Signed trial 16059, c04. Invocation and scope in `F02-19-ext-index-type-uint8/evidence/native.sh` and `F02-19-ext-index-type-uint8/REVIEW.md`.

`F02-19-ext-index-type-uint8/evidence/native.log`

```text
PASS VK_EXT_index_type_uint8 pixel readback
RUNNER_EXIT=0
```

## KHR byte indices

Signed trial 16059, c04. Invocation and scope in `F02-20-khr-index-type-uint8/evidence/native.sh` and `F02-20-khr-index-type-uint8/REVIEW.md`.

`F02-20-khr-index-type-uint8/evidence/native.log`

```text
PASS VK_EXT_index_type_uint8 pixel readback
PASS VK_KHR_index_type_uint8 pixel readback
RUNNER_EXIT=0
```

## List restart

Signed trial 16059, c04. Invocation and scope in `F02-21b-primitive-topology-list-restart/HANDOFF.md` and `F02-21b-primitive-topology-list-restart/REVIEW.md`.

`F02-21b-primitive-topology-list-restart/evidence/list_restart.log`

```text
PASS VK_EXT_primitive_topology_list_restart pixel readback
RUNNER_EXIT=0
```

## Depth clip enable

Signed trial 16059, c04. Invocation and scope in `F02-22-depth-clip-enable/evidence/native.sh` and `F02-22-depth-clip-enable/REVIEW.md`.

`F02-22-depth-clip-enable/evidence/native.log`

```text
PASS VK_EXT_depth_clip_enable pixel readback
RUNNER_EXIT=0
```

## Depth clip control

Signed trial 16059, c04. Invocation and scope in `F02-23-depth-clip-control/evidence/native.sh` and `F02-23-depth-clip-control/REVIEW.md`.

`F02-23-depth-clip-control/evidence/native.log`

```text
PASS VK_EXT_depth_clip_control pixel readback
RUNNER_EXIT=0
```

## Raster

Signed trial 11011, c01. Args `raster C:\Windows\System32\vulkan-1.dll` from `G01-04-advertised-extensions/evidence/scripts/run-raster.ps1`.

`G01-04-advertised-extensions/evidence/trial-11011/raster.log`

```text
summary checks=1814 failures=0 cases=117 mode=raster
RUNNER_EXIT=0
```

## Output

Signed trial 11011, c01. Args `output C:\Windows\System32\vulkan-1.dll` from `G01-04-advertised-extensions/evidence/scripts/run-output.ps1`.

`G01-04-advertised-extensions/evidence/trial-11011/output.log`

```text
summary checks=1800 failures=0 cases=111 mode=output
RUNNER_EXIT=0
```

## Fragment

Signed trial 11011, c01. Args `C:\Windows\System32\vulkan-1.dll --require-graphics` from `G01-04-advertised-extensions/evidence/scripts/run-fragment.ps1`.

`G01-04-advertised-extensions/evidence/trial-11011/fragment.log`

```text
PASS: 16 groups, 258 submissions, 258 images of 64x48 compared, 0 draw packets tiled
RUNNER_EXIT=0
```

## Native subpass

Signed trial 11035, c01. Args `C:\Windows\System32\vulkan-1.dll` from `G01-11-vertex-limits-one-binding/evidence/scripts/run-native-subpass.ps1`.

`G01-11-vertex-limits-one-binding/evidence/trial-11035/native-subpass.log`

```text
GROUP next-subpass PASS cases=7 checks=316
GROUP depth-bias PASS cases=18 checks=162
summary checks=478 failures=0 cases=25
RUNNER_EXIT=0
```

## Core output state

Signed trial 16812, c02. Args `core vulkan-1.dll` from `F03-07-core-dynamic-state/evidence/replay/native.sh`. This receipt is for the output-state executable.

`F03-07-core-dynamic-state/evidence/native/core-dynamic.log`

```text
CORE_DYNAMIC failures=0 cases=5
RUNNER_EXIT=0
```

## Large framebuffer (installed)

Signed trial 14026, c01. Loader argv and switch set are recorded in `G04-11-framebuffer-viewport-limits/HANDOFF.md`. The direct run passes the installed module as `--icd=…`.

`G04-11-framebuffer-viewport-limits/evidence/native-14026/large-installed.log`

```text
PASS group limits checks=12 failures=0
PASS group corners checks=5 failures=0
PASS group full checks=5 failures=0
PASS group bounds checks=15 failures=0
PASS group negative-height checks=9 failures=0
PASS group render-area checks=5 failures=0
RESULT PASS: 6 groups, 51 checks
RUNNER_EXIT=0
```

## Large framebuffer (direct-installed)

Signed trial 14026, c01. Loader argv and switch set are recorded in `G04-11-framebuffer-viewport-limits/HANDOFF.md`. The direct run passes the installed module as `--icd=…`.

`G04-11-framebuffer-viewport-limits/evidence/native-14026/large-direct-installed.log`

```text
PASS group limits checks=12 failures=0
PASS group corners checks=5 failures=0
PASS group full checks=5 failures=0
PASS group bounds checks=15 failures=0
PASS group negative-height checks=9 failures=0
PASS group render-area checks=5 failures=0
RESULT PASS: 6 groups, 51 checks
RUNNER_EXIT=0
```

## Unresolved modes

The reviewed core output-state capture does not exercise the standalone
`dynamic_state` recording runner. No corresponding c-series receipt was
identified for that runner's release or attachment-work route. Current
feature-gated raster and subpass modes also require their own mode-specific
qualification. A separate legacy raster receipt for the dynamic-rendering
route is `F01-13-public-dynamic-rendering/evidence/dynamic-rendering.log`.
None of the excerpts establishes a portable loader, shader and compiler
closure or a current manifest verdict for the ten executables.
