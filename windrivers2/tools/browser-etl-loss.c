/* Report finalized ETL loss counters and optionally raw Kernel-Process records. */
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <stdlib.h>
#include <limits.h>
#include <stddef.h>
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
    int payload;
    int raw_qpc;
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

enum { MAX_SCHEMA = 65536, MAX_PROPERTY = 4096,
       TDH_INTYPE_UNICODESTRING = 1, TDH_INTYPE_UINT32 = 8,
       TDH_INTYPE_FILETIME = 17, TDH_OUTTYPE_PID = 20,
       TDH_OUTTYPE_DATETIME = 2, TDH_OUTTYPE_STRING = 1 };
static int property_info(PTRACE_EVENT_INFO info, ULONG bytes, const wchar_t *name,
                         USHORT type, USHORT out_type)
{
    if (info->PropertyCount > 256 || info->TopLevelPropertyCount > info->PropertyCount ||
        (size_t)info->PropertyCount > (bytes - offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray)) /
                                      sizeof(EVENT_PROPERTY_INFO)) return 0;
    int found = 0;
    for (ULONG i = 0; i < info->TopLevelPropertyCount; ++i) {
        EVENT_PROPERTY_INFO *p = &info->EventPropertyInfoArray[i];
        if (p->NameOffset >= bytes || (p->NameOffset & 1) ||
            bytes - p->NameOffset < sizeof(wchar_t)) return 0;
        const wchar_t *n = (const wchar_t *)((const BYTE *)info + p->NameOffset);
        size_t limit = (bytes - p->NameOffset) / sizeof(wchar_t);
        if (!wmemchr(n, 0, limit)) return 0;
        if (wcscmp(n, name) == 0) {
            if (p->Flags != 0 || p->nonStructType.InType != type ||
                p->nonStructType.OutType != out_type || found) return 0;
            found = 1;
        }
    }
    return found;
}
static ULONG get_bounded(PEVENT_RECORD rec, const wchar_t *name, BYTE *out,
                         ULONG *length)
{
    PROPERTY_DATA_DESCRIPTOR d = {(ULONGLONG)(ULONG_PTR)name, ULONG_MAX, 0};
    ULONG n = 0;
    ULONG st = TdhGetPropertySize(rec, 0, NULL, 1, &d, &n);
    if (st != ERROR_SUCCESS) return st;
    if (!n || n > MAX_PROPERTY) return ERROR_BAD_LENGTH;
    st = TdhGetProperty(rec, 0, NULL, 1, &d, n, out);
    if (st == ERROR_SUCCESS) *length = n;
    return st;
}
static void emit_tdh(PEVENT_RECORD rec)
{
    BYTE schema[MAX_SCHEMA], value[MAX_PROPERTY];
    ULONG size = sizeof(schema), n = 0, st;
    unsigned id = rec->EventHeader.EventDescriptor.Id;
    unsigned ver = rec->EventHeader.EventDescriptor.Version;
    st = TdhGetEventInformation(rec, 0, NULL, (PTRACE_EVENT_INFO)schema, &size);
    printf(",\"tdh_status\":%lu,\"schema_size\":%lu,\"schema_version\":%u",
           st, size, ver);
    if (st != ERROR_SUCCESS) return;
    if (size > MAX_SCHEMA || size < offsetof(TRACE_EVENT_INFO, EventPropertyInfoArray)) {
        fputs(",\"schema_status\":\"invalid_size\"", stdout); return;
    }
    PTRACE_EVENT_INFO info = (PTRACE_EVENT_INFO)schema;
    if (info->EventDescriptor.Id != id || info->EventDescriptor.Version != ver ||
        !((id == 1 && ver == 4) || (id == 2 && ver == 2) ||
          ((id == 5 || id == 6) && ver == 0))) {
        fputs(",\"schema_status\":\"unsupported_version\"", stdout); return;
    }
    if (!property_info(info,size,L"ProcessID",TDH_INTYPE_UINT32,TDH_OUTTYPE_PID) ||
        ((id==1 || id==2) ? !property_info(info,size,L"CreateTime",TDH_INTYPE_FILETIME,TDH_OUTTYPE_DATETIME) :
                             !property_info(info,size,L"ImageName",TDH_INTYPE_UNICODESTRING,TDH_OUTTYPE_STRING))) {
        fputs(",\"schema_status\":\"required_property_mismatch\"", stdout); return;
    }
    fputs(",\"schema_status\":\"ok\"",stdout);
    st = get_bounded(rec,L"ProcessID",value,&n);
    printf(",\"pid_status\":%lu",st);
    if (st==ERROR_SUCCESS && n==4) {
        DWORD pid; memcpy(&pid,value,4); printf(",\"decoded_pid\":%lu",pid);
    } else if(st==ERROR_SUCCESS) fputs(",\"pid_size_mismatch\":true",stdout);
    if (id==1 || id==2) {
        st=get_bounded(rec,L"CreateTime",value,&n);
        printf(",\"birth_status\":%lu",st);
        if(st==ERROR_SUCCESS && n==8) {
            ULONGLONG birth; memcpy(&birth,value,8);
            printf(",\"decoded_birth\":%llu",(unsigned long long)birth);
        } else if(st==ERROR_SUCCESS) fputs(",\"birth_size_mismatch\":true",stdout);
    } else {
        st=get_bounded(rec,L"ImageName",value,&n);
        printf(",\"image_status\":%lu,\"image_bytes\":%lu",st,n);
        if(st==ERROR_SUCCESS && n>=2 && !(n&1) && value[n-1]==0 && value[n-2]==0) {
            fputs(",\"image_utf16le_hex\":\"",stdout);
            for(ULONG i=0;i<n-2;++i) printf("%02x",value[i]);
            fputc('"',stdout);
        } else if(st==ERROR_SUCCESS) fputs(",\"image_size_mismatch\":true",stdout);
    }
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
           "\"event_id\":%u,\"version\":%u,\"opcode\":%u,",
           id, header->EventDescriptor.Version, header->EventDescriptor.Opcode) < 0)
        state->record_error = "Kernel-Process record output failed";
    if (state->raw_qpc &&
        /* Ordinal is the one-based order of selected events in this ETL. */
        printf("\"record_ordinal\":%u,\"time_qpc\":%llu,",
               state->count, (unsigned long long)header->TimeStamp.QuadPart) < 0)
        state->record_error = "Kernel-Process record output failed";
    if (!state->raw_qpc &&
        printf("\"time_filetime\":%llu,",
               (unsigned long long)header->TimeStamp.QuadPart) < 0)
        state->record_error = "Kernel-Process record output failed";
    if (printf("\"header_pid\":%lu,\"header_tid\":%lu,\"payload_length\":%u,"
           "\"payload_fnv1a64\":\"%016llx\"",
           header->ProcessId, header->ThreadId, record->UserDataLength,
           (unsigned long long)payload_hash(record->UserData, record->UserDataLength)) < 0)
        state->record_error = "Kernel-Process record output failed";
    if (state->payload) emit_tdh(record);
    if (fputs("}\n", stdout) == EOF) state->record_error = "Kernel-Process record output failed";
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
    } else if (argc == 3 && wcscmp(argv[1], L"--payload-records") == 0) {
        state.records = state.payload = 1;
        path = argv[2];
    } else if (argc == 3 && wcscmp(argv[1], L"--raw-qpc-records") == 0) {
        state.records = state.raw_qpc = 1;
        path = argv[2];
    } else {
        fwprintf(stderr, L"usage: browser-etl-loss.exe [--records|--payload-records|--raw-qpc-records] trace.etl\n");
        return 2;
    }

    EVENT_TRACE_LOGFILEW log = {0};
    log.LogFileName = (LPWSTR)path;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD |
        (state.raw_qpc ? PROCESS_TRACE_MODE_RAW_TIMESTAMP : 0);
    log.Context = &state;
    log.EventRecordCallback = count_record;
    TRACEHANDLE trace = OpenTraceW(&log);
    if (trace == INVALID_PROCESSTRACE_HANDLE) {
        fprintf(stderr, "OpenTraceW failed: %lu\n", GetLastError());
        return 1;
    }
    if (state.raw_qpc) {
        if (log.LogfileHeader.ReservedFlags != 1 ||
            log.LogfileHeader.PerfFreq.QuadPart <= 0) {
            fprintf(stderr, "raw QPC requires clock type 1 and positive frequency (type %lu, frequency %lld)\n",
                    log.LogfileHeader.ReservedFlags,
                    (long long)log.LogfileHeader.PerfFreq.QuadPart);
            CloseTrace(trace);
            return 1;
        }
        if (printf("{\"type\":\"etl_clock\",\"clock\":\"qpc\",\"clock_type\":%lu,"
                   "\"qpc_frequency_hz\":%llu}\n",
                   log.LogfileHeader.ReservedFlags,
                   (unsigned long long)log.LogfileHeader.PerfFreq.QuadPart) < 0) {
            CloseTrace(trace);
            fputs("ETL output failed\n", stderr);
            return 1;
        }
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
