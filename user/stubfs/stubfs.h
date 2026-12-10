/* SPDX-License-Identifier: GPL-3.0-only */
/* stubfs.h - what stubfs's MIG servers need of it (Phase 7 step 4): the
 * type of a request's target and its translation (mig-mutate.h). */
#ifndef JOIST_USER_STUBFS_H
#define JOIST_USER_STUBFS_H

#include <mach.h>

struct stubfs_open;
typedef struct stubfs_open *stubfs_open_t;

stubfs_open_t stubfs_begin(mach_port_t name);
stubfs_open_t stubfs_begin_payload(unsigned long payload);
void stubfs_end(stubfs_open_t o);

/* stubreg.defs' kinds. */
#define STUBREG_FS   1
#define STUBREG_PROC 2

#endif
