#ifndef OSVGPU_CONTROL_H
#define OSVGPU_CONTROL_H

#include <ntddk.h>

void *osvgpu_control_create(void);
void osvgpu_control_destroy(void *control);
NTSTATUS osvgpu_control_dispatch(void *control, ULONG code, void *buffer,
                                 ULONG input_bytes, ULONG output_bytes,
                                 ULONG_PTR *information);

#endif
