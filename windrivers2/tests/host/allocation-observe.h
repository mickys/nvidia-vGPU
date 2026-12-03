/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_ALLOCATION_OBSERVE_H
#define OSVGPU_ALLOCATION_OBSERVE_H
/* Admission verdicts at the legacy pre-MDL boundary and arguments immediately
 * before the RM reservation. The KMD's actual backing and flags are tested
 * separately with a responding fake RM host. */
enum backing { rejected = STATUS_INVALID_PARAMETER, user_pages = 1, driver_pages };
static BOOLEAN checking_admission;
static unsigned observed_user_probes;
static ULONG observed_kind, observed_alignment;
#endif
