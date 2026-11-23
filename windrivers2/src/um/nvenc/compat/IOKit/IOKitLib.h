/* The reference encoder's rm.h names two IOKit connection types. On Windows
 * the OSVGPU miniport owns the RM client, so they are plain placeholders. */
#pragma once
typedef unsigned int io_connect_t;
