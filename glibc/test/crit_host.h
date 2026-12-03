/* SPDX-License-Identifier: GPL-3.0-only */
/* crit_host.h - a bucket's lock as a critical section, counted on the host
 * (test_gsync.c's jg_test_crit): joist-gsync.c is built with this included
 * first (the Makefile's -include), so its JG_CRIT_ENTER and JG_CRIT_LEAVE
 * count, as sysdeps/joist's joist-sync.c makes them count in the calling
 * thread's record (Phase 7 step 3). */
#ifndef CRIT_HOST_H
#define CRIT_HOST_H

void jg_test_crit(int d);
#define JG_CRIT_ENTER() jg_test_crit(1)
#define JG_CRIT_LEAVE() jg_test_crit(-1)

#endif
