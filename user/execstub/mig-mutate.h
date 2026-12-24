/* SPDX-License-Identifier: GPL-3.0-only */
/* mig-mutate.h - execstub's requests' target (Phase 7 step 7): the one
   port it serves, found by its badge (libports on Joist). Only macro
   definitions belong in this file. */
#define FILE_INTRAN execstub_port_t execstub_begin (file_t)
#define FILE_INTRAN_PAYLOAD execstub_port_t execstub_begin_payload
#define FILE_DESTRUCTOR execstub_end (execstub_port_t)
#define EXEC_IMPORTS import "execstub.h";
