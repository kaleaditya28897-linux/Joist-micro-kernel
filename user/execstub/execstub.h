/* SPDX-License-Identifier: GPL-3.0-only */
/* execstub.h - what execstub's MIG server needs of it (Phase 7 step 7):
 * the type of a request's target and its translation (mig-mutate.h). */
#ifndef JOIST_USER_EXECSTUB_H
#define JOIST_USER_EXECSTUB_H

#include <mach.h>

struct execstub_port;
typedef struct execstub_port *execstub_port_t;

execstub_port_t execstub_begin(mach_port_t name);
execstub_port_t execstub_begin_payload(unsigned long payload);
void execstub_end(execstub_port_t p);

/* stubreg.defs' kind. */
#define STUBREG_EXEC 4

#endif
