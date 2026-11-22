/* SPDX-License-Identifier: MIT */
/* Offline ETL reader. Build with x86_64-w64-mingw32-gcc -municode -ladvapi32
 * (put -ladvapi32 after the source). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <stdio.h>
#include <string.h>

static const GUID umd =
    {0x922f7743, 0xa85b, 0x4eb7, {0x8e, 0xed, 0x91, 0x86, 0x18, 0xc4, 0x60, 0x65}};
static const GUID kmd =
    {0x0d2ea40c, 0x525e, 0x4c64, {0xbd, 0x06, 0x36, 0xe9, 0x11, 0x26, 0x65, 0x9c}};
static const GUID route =
    {0xb3bec531, 0x8a9d, 0x44d1, {0x8b, 0x2f, 0x5c, 0x70, 0xc9, 0x52, 0x03, 0x69}};
static const GUID source_address =
    {0x5372758d, 0x56ef, 0x4097, {0x96, 0x52, 0xe8, 0xc0, 0xef, 0x60, 0x8a, 0x1d}};
static const GUID source_identity =
    {0xc5279118, 0x4dfa, 0x42f1, {0x9e, 0x47, 0xfa, 0x6e, 0x12, 0x4b, 0xeb, 0xd0}};
static const GUID allocation =
    {0x94c83253, 0x6dc6, 0x4860, {0xb5, 0xaf, 0xd4, 0x0b, 0x84, 0x68, 0xad, 0x3e}};
static ULONG buffer_loss;
static int malformed;

static ULONG WINAPI buffer(EVENT_TRACE_LOGFILEW *log)
{
    if (log->EventsLost > buffer_loss)
        buffer_loss = log->EventsLost;
    return TRUE;
}

static void WINAPI event(EVENT_RECORD *record)
{
    const EVENT_HEADER *h = &record->EventHeader;
    const unsigned char *bytes = record->UserData;
    const int is_source_address = !memcmp(&h->ProviderId, &source_address, sizeof(source_address));
    const int is_source_identity = !memcmp(&h->ProviderId, &source_identity, sizeof(source_identity));
    const int is_allocation = !memcmp(&h->ProviderId, &allocation, sizeof(allocation));
    if (is_allocation || is_source_identity || is_source_address || !memcmp(&h->ProviderId, &route, sizeof(route))) {
        if (!(h->Flags & EVENT_HEADER_FLAG_CLASSIC_HEADER) ||
            h->EventDescriptor.Opcode != 1 || record->UserDataLength != (is_allocation ? 72 : is_source_identity ? 432 : is_source_address ? 72 : 48)) {
            malformed = 1;
            return;
        }
        unsigned allocation_version = 0;
        if (is_allocation) {
            /* The GUID and payload length are shared by both wire versions. */
            memcpy(&allocation_version, bytes + 24, sizeof(allocation_version));
            if (allocation_version != 1 && allocation_version != 2) {
                malformed = 1;
                return;
            }
        }
        printf("%s %lld ", is_allocation ? (allocation_version == 1 ? "ALLOCATION-V1" : "ALLOCATION-V2") : is_source_identity ? "SOURCE-IDENTITY-V1" :
               is_source_address ? "SOURCE-ADDRESS-V1" : "PRESENT-ROUTE-V1",
               h->TimeStamp.QuadPart);
        for (unsigned i = 0; i < record->UserDataLength; ++i)
            printf("%02x", bytes[i]);
        puts("");
    } else if (!memcmp(&h->ProviderId, &umd, sizeof(umd))) {
        const WCHAR *line = record->UserData;
        unsigned count = record->UserDataLength / sizeof(*line);
        if (!(h->Flags & EVENT_HEADER_FLAG_STRING_ONLY) ||
            record->UserDataLength % sizeof(*line) || !count || line[count - 1]) {
            malformed = 1;
            return;
        }
        for (unsigned i = 0; i + 1 < count; ++i) {
            if (line[i] < 32 || line[i] > 126) {
                malformed = 1;
                return;
            }
        }
        printf("PRESENT-UMD %lu %lu %lld %ls\n", h->ProcessId, h->ThreadId,
               h->TimeStamp.QuadPart, line);
    } else if (!memcmp(&h->ProviderId, &kmd, sizeof(kmd))) {
        if (!(h->Flags & EVENT_HEADER_FLAG_CLASSIC_HEADER) ||
            h->EventDescriptor.Opcode != 1 || record->UserDataLength != 160) {
            malformed = 1;
            return;
        }
        printf("PRESENT-KMD %lu %lu %lld ", h->ProcessId, h->ThreadId, h->TimeStamp.QuadPart);
        for (unsigned i = 0; i < record->UserDataLength; ++i)
            printf("%02x", bytes[i]);
        puts("");
    }
}

int wmain(int argc, WCHAR **argv)
{
    if (argc != 2) {
        fputs("usage: export_present_operands.exe capture.etl\n", stderr);
        return 2;
    }
    EVENT_TRACE_LOGFILEW log = {0};
    log.LogFileName = argv[1];
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback = event;
    log.BufferCallback = buffer;
    TRACEHANDLE trace = OpenTraceW(&log);
    if (trace == INVALID_PROCESSTRACE_HANDLE) {
        fprintf(stderr, "OpenTraceW failed (%lu)\n", GetLastError());
        return 2;
    }
    const TRACE_LOGFILE_HEADER *header = &log.LogfileHeader;
    int complete = header->ReservedFlags == 1 && header->PerfFreq.QuadPart > 0 &&
        header->EndTime.QuadPart && header->BuffersWritten &&
        !(header->LogFileMode & EVENT_TRACE_FILE_MODE_CIRCULAR);
    ULONG status = ProcessTrace(&trace, 1, NULL, NULL);
    CloseTrace(trace);
    complete = complete && !status && !malformed &&
        !header->EventsLost && !header->BuffersLost && !buffer_loss;
    printf("ETL complete=%d qpc_hz=%lld events_lost=%lu buffers_lost=%lu\n",
           complete, header->PerfFreq.QuadPart, header->EventsLost, header->BuffersLost);
    return complete && !fflush(stdout) && !ferror(stdout) ? 0 : 2;
}
