/* Report finalized ETL loss counters and optionally raw Kernel-Process records. */
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static const GUID kernel_process = {0x22fb2cd6, 0x0e7b, 0x422b,
    {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};

enum { MAX_RECORDS = 100000 };

typedef struct {
    unsigned count;
    int records;
    const char *record_error;
} reader_state;

/* FNV-1a covers exactly UserDataLength bytes; zero-length payloads are valid. */
static uint64_t payload_hash(const void *data, USHORT length)
{
    const unsigned char *bytes = data;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (USHORT i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static void WINAPI count_record(PEVENT_RECORD record)
{
    reader_state *state = record->UserContext;
    const EVENT_HEADER *header = &record->EventHeader;
    unsigned id = header->EventDescriptor.Id;
    if (memcmp(&header->ProviderId, &kernel_process, sizeof(GUID)) != 0 ||
        (id != 1 && id != 2 && id != 5 && id != 6))
        return;
    if (!state->records) {
        ++state->count;
        return;
    }
    if (state->record_error)
        return;
    if (state->count == MAX_RECORDS) {
        state->record_error = "Kernel-Process record output limit exceeded";
        return;
    }
    ++state->count;
    /* ProcessTrace converts the timestamp to FILETIME unless RAW_TIMESTAMP is set. */
    if (printf("{\"type\":\"kernel_process_record\",\"provider\":\"22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716\","
           "\"event_id\":%u,\"version\":%u,\"opcode\":%u,\"time_filetime\":%llu,"
           "\"header_pid\":%lu,\"header_tid\":%lu,\"payload_length\":%u,"
           "\"payload_fnv1a64\":\"%016llx\"}\n",
           id, header->EventDescriptor.Version, header->EventDescriptor.Opcode,
           (unsigned long long)header->TimeStamp.QuadPart,
           header->ProcessId, header->ThreadId, record->UserDataLength,
           (unsigned long long)payload_hash(record->UserData, record->UserDataLength)) < 0)
        state->record_error = "Kernel-Process record output failed";
}

int wmain(int argc, wchar_t **argv)
{
    reader_state state = {0};
    const wchar_t *path;
    if (argc == 2) {
        path = argv[1];
    } else if (argc == 3 && wcscmp(argv[1], L"--records") == 0) {
        state.records = 1;
        path = argv[2];
    } else {
        fwprintf(stderr, L"usage: browser-etl-loss.exe [--records] trace.etl\n");
        return 2;
    }

    EVENT_TRACE_LOGFILEW log = {0};
    log.LogFileName = (LPWSTR)path;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    log.Context = &state;
    log.EventRecordCallback = count_record;
    TRACEHANDLE trace = OpenTraceW(&log);
    if (trace == INVALID_PROCESSTRACE_HANDLE) {
        fprintf(stderr, "OpenTraceW failed: %lu\n", GetLastError());
        return 1;
    }
    ULONG status = ProcessTrace(&trace, 1, NULL, NULL);
    ULONG closed = CloseTrace(trace);
    if (status != ERROR_SUCCESS || closed != ERROR_SUCCESS) {
        fprintf(stderr, "Trace read/close failed: %lu/%lu\n", status, closed);
        return 1;
    }

    if (state.record_error) {
        fprintf(stderr, "%s\n", state.record_error);
        return 1;
    }
    if (printf(state.records ? "{\"type\":\"etl_summary\",\"events_lost\":%lu,\"buffers_lost\":%lu,"
                           "\"buffers_written\":%lu,\"provider_records\":%u}\n"
                         : "{\"events_lost\":%lu,\"buffers_lost\":%lu,"
                           "\"buffers_written\":%lu,\"provider_records\":%u}\n",
           log.LogfileHeader.EventsLost, log.LogfileHeader.BuffersLost,
           log.LogfileHeader.BuffersWritten, state.count) < 0 || fflush(stdout) != 0) {
        fputs("ETL output failed\n", stderr);
        return 1;
    }
    return 0;
}
