/* SPDX-License-Identifier: GPL-3.0-only */
/* mig-mutate.h - stubfs's requests' targets (Phase 7 step 4): every file_t
   and io_t a request names is one of its opens, found by the port's badge
   (libports on Joist), as the Hurd's servers' mig-mutate.h has it. Only
   macro definitions belong in this file. */
#define FILE_INTRAN stubfs_open_t stubfs_begin (file_t)
#define FILE_INTRAN_PAYLOAD stubfs_open_t stubfs_begin_payload
#define FILE_DESTRUCTOR stubfs_end (stubfs_open_t)
#define FILE_IMPORTS import "stubfs.h";

#define IO_INTRAN stubfs_open_t stubfs_begin (io_t)
#define IO_INTRAN_PAYLOAD stubfs_open_t stubfs_begin_payload
#define IO_DESTRUCTOR stubfs_end (stubfs_open_t)
#define IO_IMPORTS import "stubfs.h";
