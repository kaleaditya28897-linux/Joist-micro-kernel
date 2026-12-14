/* SPDX-License-Identifier: GPL-3.0-only */
/* procstub.h - what procstub's MIG server needs of it (Phase 7 step 4):
 * the type of a request's target and its translation (mig-mutate.h). */
#ifndef JOIST_USER_PROCSTUB_H
#define JOIST_USER_PROCSTUB_H

#include <mach.h>

struct procstub_proc;
typedef struct procstub_proc *procstub_proc_t;

procstub_proc_t procstub_begin(mach_port_t name);
procstub_proc_t procstub_begin_payload(unsigned long payload);
void procstub_end(procstub_proc_t p);

/* stubreg.defs' kinds. */
#define STUBREG_FS   1
#define STUBREG_PROC 2
#define STUBREG_PROC2 3 /* "procstub 2": the second process's port */

#endif
