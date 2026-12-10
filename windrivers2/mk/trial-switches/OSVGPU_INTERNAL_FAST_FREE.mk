# Walk existing run heads directly for full-unit repeated invalidations.
OSVGPU_INTERNAL_FAST_FREE ?= 0
override SYS_FEATURE_SWITCHES += OSVGPU_INTERNAL_FAST_FREE
