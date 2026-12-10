# Card #607 discovery build, off: with 1 the GPU-MMU NVUMD miniport answers an
# RM control it has no entry for (parameters up to 0x40 bytes, the caller's own
# device) with RM status 0 and logs it and the other refused NVDA escapes in
# NvUmdDiscoveredRmControlsTrace and NvUmdRefusedEscapesTrace. Only in the
# nvumd-discover profile; needs OSVGPU_INTERNAL_GPUMMU and
# OSVGPU_INTERNAL_NVUMD_SUBMIT.
OSVGPU_DIAGNOSTIC_NVESC_DISCOVER ?= 0
override SYS_FEATURE_SWITCHES += OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
