Add one fragment named after the switch, for example
`OSVGPU_INTERNAL_EXAMPLE.mk`.

```make
OSVGPU_INTERNAL_EXAMPLE ?= 0
override SYS_FEATURE_SWITCHES += OSVGPU_INTERNAL_EXAMPLE
```

Use `UMD_FEATURE_SWITCHES` for a UMD switch, or register in both lists
if both drivers use it. The lists have override precedence, so registrations
must also use `override`. Make checks that every fragment's basename appears
in at least one list.
