#ifndef OSVGPU_RINGLOG_SNAPSHOT_H
#define OSVGPU_RINGLOG_SNAPSHOT_H

#include <stddef.h>
#include <string.h>

#include "osvgpu/escape.h"
#include "osvgpu/ringlog.h"

typedef int32_t (*ringlog_query)(void *context, osvgpu_ringlog_escape *packet,
                                size_t capacity);

static size_t ringlog_snapshot(ringlog_query query, void *context,
                              osvgpu_ringlog_escape *packet, int32_t *escape_status)
{
    *packet = (osvgpu_ringlog_escape){
        .magic = OSVGPU_ESCAPE_MAGIC,
        .version = OSVGPU_ESCAPE_VERSION,
        .operation = OSVGPU_ESCAPE_RINGLOG,
    };
    *escape_status = query(context, packet, sizeof(*packet));
    if (*escape_status < 0)
        return 0;

    const osvgpu_ringlog_header *header = &packet->header;
    if (memcmp(header->magic, "OSVGRING", 8) ||
        header->version != OSVGPU_RINGLOG_VERSION ||
        header->header_size != sizeof(*header) ||
        header->record_size != sizeof(packet->records[0]) ||
        header->count > OSVGPU_RINGLOG_CAPACITY ||
        header->count != (header->last_sequence < OSVGPU_RINGLOG_CAPACITY
                              ? header->last_sequence : OSVGPU_RINGLOG_CAPACITY))
        return 0;

    for (uint32_t i = 0; i < header->count; ++i) {
        const osvgpu_ringlog_record *record = &packet->records[i];
        if (record->sequence != header->last_sequence - header->count + 1 + i ||
            record->reserved != 0)
            return 0;
    }
    return sizeof(*header) + header->count * sizeof(packet->records[0]);
}

#endif
