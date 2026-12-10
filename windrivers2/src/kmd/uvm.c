/* Diagnostic companion: trace UVM requests, without claiming UVM support. */
#include <ntifs.h>
#include <wdmsec.h>
#include "osvgpu/uvm_trace.h"

static const GUID uvm_class = {0x3e92f08d,0x263f,0x419c,{0x8e,0xda,0x3e,0xb5,0xeb,0xbb,0x99,0xca}};
static UNICODE_STRING link_name = RTL_CONSTANT_STRING(L"\\DosDevices\\UVMLiteController");
static UNICODE_STRING trace_name = RTL_CONSTANT_STRING(L"UvmIoctlTrace");
static HANDLE service_key;
static KMUTEX mutex;
static osvgpu_uvm_ring ring;

static NTSTATUS finish(PIRP irp, NTSTATUS status)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS lifecycle(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    return finish(irp, STATUS_SUCCESS);
}

static NTSTATUS control(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG in = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out = stack->Parameters.DeviceIoControl.OutputBufferLength;
    UCHAR prefix[OSVGPU_UVM_PREFIX];
    SIZE_T length = min(in, sizeof(prefix)), copied = 0;
    UNREFERENCED_PARAMETER(device);

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || irp->RequestorMode != UserMode)
        return finish(irp, STATUS_NOT_SUPPORTED);
    if ((code & 3) == METHOD_NEITHER) {
        MM_COPY_ADDRESS source;
        source.VirtualAddress = stack->Parameters.DeviceIoControl.Type3InputBuffer;
        ULONG_PTR address = (ULONG_PTR)source.VirtualAddress;
        if (length && address && address <= (ULONG_PTR)MmHighestUserAddress - (length - 1) &&
            IoGetRequestorProcess(irp) == PsGetCurrentProcess())
            MmCopyMemory(prefix, source, length, MM_COPY_MEMORY_VIRTUAL, &copied);
    } else if (length && irp->AssociatedIrp.SystemBuffer) {
        RtlCopyMemory(prefix, irp->AssociatedIrp.SystemBuffer, length);
        copied = length;
    }
    KeWaitForSingleObject(&mutex, Executive, KernelMode, FALSE, NULL);
    osvgpu_uvm_append(&ring, code, in, out, prefix, copied);
    NTSTATUS saved = ZwSetValueKey(service_key, &trace_name, 0, REG_BINARY, &ring, sizeof(ring));
    KeReleaseMutex(&mutex, FALSE);
    if (!NT_SUCCESS(saved))
        KdPrint(("osvgpu-uvm: trace write failed %08lx\n", saved));
    return finish(irp, STATUS_NOT_SUPPORTED);
}

static void unload(PDRIVER_OBJECT driver)
{
    IoDeleteSymbolicLink(&link_name);
    IoDeleteDevice(driver->DeviceObject);
    ZwClose(service_key);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\UVMLiteController");
    UNICODE_STRING acl = RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)");
    OBJECT_ATTRIBUTES attributes;
    PDEVICE_OBJECT device;
    InitializeObjectAttributes(&attributes, registry, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&service_key, KEY_SET_VALUE, &attributes);
    if (!NT_SUCCESS(status))
        return status;
    KeInitializeMutex(&mutex, 0);
    ring.version = OSVGPU_UVM_VERSION;
    status = ZwSetValueKey(service_key, &trace_name, 0, REG_BINARY, &ring, sizeof(ring));
    if (NT_SUCCESS(status))
        status = IoCreateDeviceSecure(driver, 0, &name, FILE_DEVICE_UNKNOWN,
            FILE_DEVICE_SECURE_OPEN, FALSE, &acl, &uvm_class, &device);
    if (!NT_SUCCESS(status)) {
        ZwClose(service_key);
        return status;
    }
    driver->MajorFunction[IRP_MJ_CREATE] = lifecycle;
    driver->MajorFunction[IRP_MJ_CLOSE] = lifecycle;
    driver->MajorFunction[IRP_MJ_CLEANUP] = lifecycle;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = control;
    driver->DriverUnload = unload;
    status = IoCreateSymbolicLink(&link_name, &name);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        ZwClose(service_key);
        return status;
    }
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
