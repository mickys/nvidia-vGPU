/* Report the finalized file header counters without translating localized output. */
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <stdio.h>
#include <string.h>

static const GUID kernel_process = {0x22fb2cd6, 0x0e7b, 0x422b,
    {0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16}};

static void WINAPI count_record(PEVENT_RECORD record)
{
    unsigned *count = record->UserContext;
    unsigned id = record->EventHeader.EventDescriptor.Id;
    if (memcmp(&record->EventHeader.ProviderId, &kernel_process, sizeof(GUID)) == 0 &&
        (id == 1 || id == 2 || id == 5 || id == 6))
        ++*count;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2) {
        fwprintf(stderr, L"usage: browser-etl-loss.exe trace.etl\n");
        return 2;
    }

    EVENT_TRACE_LOGFILEW log = {0};
    unsigned records = 0;
    log.LogFileName = argv[1];
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    log.Context = &records;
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

    printf("{\"events_lost\":%lu,\"buffers_lost\":%lu,\"buffers_written\":%lu,\"provider_records\":%u}\n",
           log.LogfileHeader.EventsLost, log.LogfileHeader.BuffersLost,
           log.LogfileHeader.BuffersWritten, records);
    return 0;
}
