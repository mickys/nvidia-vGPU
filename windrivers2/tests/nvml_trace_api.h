/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_NVML_TRACE_API_H
#define OSVGPU_NVML_TRACE_API_H

/* Win64 ABI subset of the public NVML Device Queries interface. The probe
 * resolves these exports by name so the NVML SDK is not a build dependency. */
typedef struct nvmlDevice_st *nvmlDevice_t;

typedef struct {
    unsigned long long total, free, used;
} nvmlMemory_t;

typedef struct {
    unsigned gpu, memory;
} nvmlUtilization_t;

enum {
    NVML_SUCCESS = 0,
    NVML_ERROR_INVALID_ARGUMENT = 2,
    NVML_TEMPERATURE_GPU = 0,
    NVML_DEVICE_NAME_V2_BUFFER_SIZE = 96
};

int nvmlInit_v2(void);
int nvmlDeviceGetCount_v2(unsigned *count);
int nvmlDeviceGetHandleByIndex_v2(unsigned index, nvmlDevice_t *device);
int nvmlDeviceGetName(nvmlDevice_t device, char *name, unsigned bytes);
int nvmlDeviceGetMemoryInfo(nvmlDevice_t device, nvmlMemory_t *memory);
int nvmlDeviceGetUtilizationRates(nvmlDevice_t device, nvmlUtilization_t *utilization);
int nvmlDeviceGetEncoderUtilization(nvmlDevice_t device, unsigned *utilization, unsigned *sampling_us);
int nvmlDeviceGetTemperature(nvmlDevice_t device, unsigned sensor, unsigned *temperature);
int nvmlShutdown(void);

#endif
