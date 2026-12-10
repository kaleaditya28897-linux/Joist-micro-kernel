/* SPDX-License-Identifier: GPL-3.0-only */
/* mig-mutate.h - procstub's requests' targets (Phase 7 step 4): every
   process_t a request is sent to is one of its process records, found by
   the port's badge (libports on Joist), as the Hurd's proc has it. Only
   macro definitions belong in this file. */
#define PROCESS_INTRAN procstub_proc_t procstub_begin (process_t)
#define PROCESS_INTRAN_PAYLOAD procstub_proc_t procstub_begin_payload
#define PROCESS_DESTRUCTOR procstub_end (procstub_proc_t)
#define PROCESS_IMPORTS import "procstub.h";
