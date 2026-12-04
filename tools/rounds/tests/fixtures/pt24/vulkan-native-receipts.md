# PT-24-8 legacy native Vulkan observations

Excerpts selected before the port from retained c-series receipts. Paths are relative to tmp/qualification-queue/goal3.5. CR characters stripped. Existing assertions are unchanged; these observations apply only to the recorded driver and modes.

## G03-05b-calibrated-timestamps/evidence/native/calibrated.log

```text
mode=native (installed driver)
PASS extensions VK_EXT_calibrated_timestamps VK_KHR_calibrated_timestamps
PASS limits queue, timestamps and memory
PASS time-domains vkGetPhysicalDeviceCalibrateableTimeDomains{EXT,KHR}
PASS same-clock vkGetCalibratedTimestampsEXT
PASS single-domains vkGetCalibratedTimestampsEXT
PASS correlation vkGetCalibratedTimestampsEXT
PASS concurrent vkGetCalibratedTimestampsEXT
PASS same-clock vkGetCalibratedTimestampsKHR
PASS single-domains vkGetCalibratedTimestampsKHR
PASS correlation vkGetCalibratedTimestampsKHR
PASS concurrent vkGetCalibratedTimestampsKHR
RESULT pass: checks=2952 failures=0
RUNNER_EXIT=0
```

## G03-05b-calibrated-timestamps/evidence/native/timestamp.log

```text
mode=native (installed driver)
PASS limits timestampValidBits timestampPeriod timestampComputeAndGraphics
PASS memory-limits maxMemoryAllocationCount and heap capacity
PASS availability vkCmdWriteTimestamp
PASS order vkCmdWriteTimestamp
PASS result-forms vkCmdWriteTimestamp
PASS secondary-and-render-pass vkCmdWriteTimestamp
PASS period vkCmdWriteTimestamp
PASS work vkCmdWriteTimestamp
RESULT pass: checks=392 failures=0 submissions=30
RUNNER_EXIT=0
```

## F04-12-vulkan-extension-catalog-sweep/evidence/native/catalog-sweep.log

```text
profile=release-357
RESULT PASS
```

## F04-12-vulkan-extension-catalog-sweep/evidence/native/catalog-task.log

```text
TASK_RESULT=0
```

## G04-06d-synchronization2/evidence/native-14029/all-groups.log

```text
PASS dispatch-indirect host-1x1x1 ran=1 expected=1
PASS dispatch-indirect x-zero ran=0 expected=0
PASS dispatch-indirect y-zero ran=0 expected=0
PASS dispatch-indirect z-zero ran=0 expected=0
PASS dispatch-indirect offset-empty-block ran=0 expected=0
PASS dispatch-indirect offset-other-block ran=1 expected=1
PASS dispatch-indirect offset-swapped-first ran=1 expected=1
PASS dispatch-indirect offset-swapped-other ran=0 expected=0
PASS dispatch-indirect offset-4-aligned ran=1 expected=1
PASS dispatch-indirect offset-4-before ran=0 expected=0
PASS dispatch-indirect offset-end-of-buffer ran=1 expected=1
PASS dispatch-indirect host-write-after-record ran=1 expected=1
PASS dispatch-indirect host-clear-after-record ran=0 expected=0
PASS dispatch-indirect transfer-fill-zero ran=0 expected=0
PASS dispatch-indirect transfer-copy-ones ran=1 expected=1
PASS group dispatch-indirect checks=46 failures=0
PASS group headless checks=91 failures=0
PASS wait-events host-signal
PASS wait-events set-then-wait
PASS wait-events earlier-submission
PASS wait-events two-events
PASS wait-events secondary
PASS wait-events image-layouts
PASS wait-events compute-to-transfer
PASS wait-events compute-stage-pending
PASS wait-events compute-reset
PASS group wait-events checks=31 failures=0
PASS wait-idle vkQueueWaitIdle
PASS wait-idle vkDeviceWaitIdle
PASS wait-idle vkDeviceWaitIdle-again
PASS wait-idle vkQueueWaitIdle-again
PASS wait-idle next-submit-behind-pending
PASS group wait-idle checks=57 failures=0
RESULT PASS: 4 groups, 225 checks
RUNNER_EXIT=0
```

## G04-06d-synchronization2/evidence/native-14029/s2-installed.log

```text
PASS group dispatch checks=53 failures=0
PASS barrier2 transfer-chain
PASS barrier2 compute-to-transfer
PASS barrier2 transfer-to-indirect ran=1 expected=1
PASS barrier2 image-layouts
PASS barrier2 empty-dependency
PASS group barrier2 checks=11 failures=0
PASS events2 host-signal
PASS events2 set-then-wait
PASS events2 earlier-submission-secondary
PASS events2 two-events
PASS events2 image-layouts
PASS events2 device-only
PASS events2 reset
PASS events2 compute-pending
PASS group events2 checks=27 failures=0
PASS submit2 fence-only
PASS submit2 command-buffer-order
PASS submit2 semaphores
PASS submit2 semaphore-only-batches
PASS submit2 pending
PASS group submit2 checks=14 failures=0
PASS timeline signal-value
PASS timeline wait-before-signal
PASS timeline mixed
PASS group timeline checks=12 failures=0
PASS marker2 values
PASS group marker2 checks=13 failures=0
PASS legacy empty-barrier-stages
PASS legacy empty-event-stages
PASS legacy empty-wait-stage
PASS group legacy checks=7 failures=0
PASS layouts color-attachment-optimal
PASS layouts depth-generic-layouts
PASS group layouts checks=5 failures=0
RESULT PASS: 8 groups, 142 checks
RUNNER_EXIT=0
```

## G01-02b-transfer-profiles/evidence/trial-11009/core-basics.log

```text
command=vkAllocateCommandBuffers checks=14 failed=0 result=pass
command=vkBeginCommandBuffer checks=25 failed=0 result=pass
command=vkCreateCommandPool checks=19 failed=0 result=pass
command=vkCreateDevice checks=57 failed=0 result=pass
command=vkCreateEvent checks=66 failed=0 result=pass
command=vkCreateFence checks=6 failed=0 result=pass
command=vkCreateInstance checks=18 failed=0 result=pass
command=vkCreateSemaphore checks=3 failed=0 result=pass
command=vkDestroyCommandPool checks=8 failed=0 result=pass
command=vkDestroyDevice checks=26 failed=0 result=pass
command=vkDestroyEvent checks=1 failed=0 result=pass
command=vkDestroyFence checks=1 failed=0 result=pass
command=vkDestroyInstance checks=11 failed=0 result=pass
command=vkDestroySemaphore checks=1 failed=0 result=pass
command=vkDeviceWaitIdle checks=3 failed=0 result=pass
command=vkEndCommandBuffer checks=23 failed=0 result=pass
command=vkEnumerateDeviceExtensionProperties checks=6 failed=0 result=pass
command=vkEnumerateDeviceLayerProperties checks=5 failed=0 result=pass
command=vkEnumerateInstanceExtensionProperties checks=12 failed=0 result=pass
command=vkEnumerateInstanceLayerProperties checks=3 failed=0 result=pass
command=vkEnumerateInstanceVersion checks=3 failed=0 result=pass
command=vkEnumeratePhysicalDeviceGroupsKHR checks=8 failed=0 result=pass
command=vkEnumeratePhysicalDevices checks=6 failed=0 result=pass
command=vkFreeCommandBuffers checks=14 failed=0 result=pass
command=vkGetDeviceProcAddr checks=49 failed=0 result=pass
command=vkGetDeviceQueue checks=2 failed=0 result=pass
command=vkGetEventStatus checks=128 failed=0 result=pass
command=vkGetFenceStatus checks=4 failed=0 result=pass
command=vkGetInstanceProcAddr checks=30 failed=0 result=pass
command=vkGetPhysicalDeviceFeatures checks=3 failed=0 result=pass
command=vkGetPhysicalDeviceFeatures2KHR checks=8 failed=0 result=pass
command=vkGetPhysicalDeviceProperties checks=5 failed=0 result=pass
command=vkGetPhysicalDeviceProperties2KHR checks=4 failed=0 result=pass
command=vkGetPhysicalDeviceQueueFamilyProperties checks=7 failed=0 result=pass
command=vkGetPhysicalDeviceQueueFamilyProperties2KHR checks=6 failed=0 result=pass
command=vkGetPhysicalDeviceToolPropertiesEXT checks=4 failed=0 result=pass
command=vkQueueSubmit checks=62 failed=0 result=pass
command=vkQueueWaitIdle checks=2 failed=0 result=pass
command=vkResetCommandBuffer checks=61 failed=0 result=pass
command=vkResetCommandPool checks=24 failed=0 result=pass
```

## G01-02b-transfer-profiles/evidence/trial-11009/native.log

```text
summary commands=46 failures=0 result=pass
RUNNER_EXIT=0
RESULT pass
RUNNER_EXIT=0
PASS path=loader section=vkCmdExecuteCommands two-secondaries-in-order
PASS path=loader section=vkCmdExecuteCommands resubmission
PASS path=loader section=vkCmdExecuteCommands reversed-order
PASS path=loader section=vkCmdExecuteCommands two-calls-between-primary-transfers
PASS path=loader section=vkCmdExecuteCommands re-recorded-secondary
PASS path=loader section=vkCmdPipelineBarrier image-buffer-global
PASS path=loader section=vkCmdPipelineBarrier layout-across-submissions
PASS path=loader section=vkCmdPipelineBarrier in-secondary
PASS path=icd section=vkCmdExecuteCommands two-secondaries-in-order
PASS path=icd section=vkCmdExecuteCommands resubmission
PASS path=icd section=vkCmdExecuteCommands reversed-order
PASS path=icd section=vkCmdExecuteCommands two-calls-between-primary-transfers
PASS path=icd section=vkCmdExecuteCommands re-recorded-secondary
PASS path=icd section=vkCmdPipelineBarrier image-buffer-global
PASS path=icd section=vkCmdPipelineBarrier layout-across-submissions
PASS path=icd section=vkCmdPipelineBarrier in-secondary
RESULT PASS
RUNNER_EXIT=0
RESULT pass checks=5397 failures=0 profile=graphics
RUNNER_EXIT=0
```

## G04-05d-debug-marker/evidence/native-14029/dm-installed.log

```text
RESULT PASS
RUNNER_EXIT=0
```

## G03-02b-depth-clear-native/evidence/native/depth-clear.log

```text
PASS values vkCmdClearDepthStencilImage
PASS extents vkCmdClearDepthStencilImage
PASS ranges-and-order vkCmdClearDepthStencilImage
PASS attachment-rects vkCmdClearDepthStencilImage
RESULT pass: checks=880 failures=0 submissions=51 texels=2365792
RUNNER_EXIT=0
```

## G04-09b-uniform-buffer-ranges/evidence/native-14022/limits-installed.log

```text
PASS group report checks=4 failures=0
PASS group indirect-count checks=2 failures=0
PASS group index-value checks=2 failures=0
PASS group uniform-range checks=2 failures=0
PASS group uniform-offset checks=2 failures=0
PASS group uniform-buffers checks=14 failures=0
RESULT PASS: 6 groups, 26 checks
RUNNER_EXIT=0
```

## G04-09b-uniform-buffer-ranges/evidence/native-14022/uniform-range-direct.log

```text
PASS group uniform-range checks=2 failures=0
RESULT PASS: 1 groups, 2 checks
RUNNER_EXIT=0
```

## G04-09b-uniform-buffer-ranges/evidence/native-14022/uniform-buffers-direct.log

```text
PASS group uniform-buffers checks=14 failures=0
RESULT PASS: 1 groups, 14 checks
RUNNER_EXIT=0
```

## G04-07e-main/evidence/fx/native-14041/msaa-installed.log

```text
PASS group limits checks=23 failures=0
PASS group resolve checks=12 failures=0
PASS group resolve2 checks=12 failures=0
PASS group load checks=8 failures=0
PASS group clear checks=4 failures=0
PASS group subpass checks=8 failures=0
RESULT PASS: 6 groups, 67 checks
RUNNER_EXIT=0
```

## G04-08c-push-constants-limit/evidence/native-14024/push-installed.log

```text
PASS group limits checks=1 failures=0
PASS group words checks=5 failures=0
PASS group partial checks=2 failures=0
RESULT PASS: 3 groups, 8 checks
RUNNER_EXIT=0
```

## Legacy invocation sources

The installed loader in these recipes is `C:\Windows\System32\vulkan-1.dll`. The direct ICD paths are selected from the installed package on each boot.

| Probe | Receipt trial / slot | Observed mode and source |
| --- | --- | --- |
| Calibrated timestamps, timestamp | 13048 / c03 | Loader-only, all groups. See G03-05b `evidence/trial-recipe/run-{calibrated,timestamp}.ps1`. |
| Catalogue sweep | 17030 / c03 | Loader and selected ICD, default profile. See F04-12 `evidence/native/catalog-task.ps1`. The table has since been generated from the current catalogue. |
| Compute sync, synchronization2 | 14029 / c04 | Installed then exclusive direct ICD; see G04-06d `evidence/scripts/runners.sh` and `session.log`. |
| Core basics | 11009 / c01 | `native <loader> <icd> discovery`. See G01-02b `evidence/scripts/run-core-basics.ps1`. Transfer profile evidence predates the subsequent global-priority coverage. |
| Debug marker | 14029 / c04 | `installed <loader>` and direct path. See G04-05d `evidence/scripts/runners.sh`. |
| Depth clear | 13015 / c03 | Loader-only, all groups, D16-readback trial. See G03-02b `HANDOFF.md` and `evidence/native/native.log`. |
| Limit values | 14022 / c04 | Installed baseline and explicit direct uniform-range and uniform-buffers cases. See G04-09b `evidence/scripts/runners.sh`. |
| MSAA resolve | 14041 / c01 | Installed and direct ICD, 4x color trial. See G04-07e `evidence/fx/scripts-14041/runners.sh`. |
| Push constants | 14024 / c04 | Installed and direct ICD. See G04-08c `evidence/scripts/runners.sh`. |
