# Joist's Mach layer (Phase 5 step 7): what sysdeps/joist adds to the
# build.  The files that replace the Mach layer's are found by name.
# Copyright (C) 2026 Aditya Kale.
# This file is part of the GNU C Library.
#
# The GNU C Library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# The GNU C Library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with the GNU C Library; if not, see
# <https://www.gnu.org/licenses/>.

# The port name table: joist-ports.c, which includes joist-names.c.  A
# program has one: ld.so's if it is dynamic, libc.a's if it is static
# (libc.so's joist-ports.o is empty).
ifeq ($(subdir),mach)
routines += joist-ports
endif
ifeq ($(subdir),elf)
sysdep-rtld-routines += joist-ports
endif

# MIG's runtime (joist-mig.c): one in a program, as the name table.
ifeq ($(subdir),mach)
routines += joist-mig
endif
ifeq ($(subdir),elf)
sysdep-rtld-routines += joist-mig
endif

# Threads' notifications and the futex queues (joist-sync.c, which
# includes joist-gsync.c): one in a program, as the name table.
ifeq ($(subdir),mach)
routines += joist-sync
endif
ifeq ($(subdir),elf)
sysdep-rtld-routines += joist-sync
endif

# The bootstrap port (joist-special.c): one in a program, as the table.
ifeq ($(subdir),mach)
routines += joist-special
endif
ifeq ($(subdir),elf)
sysdep-rtld-routines += joist-special
endif

# A thread stopped as the signal thread will, and libports' cancel
# (joist-intr.c; Phase 7 step 3): libc's, beside htl, whose thread table
# it reads.
ifeq ($(subdir),htl)
routines += joist-intr
endif

# Threads' stacks freed (joist-stack.c; Phase 7 step 5, part 2): the idle
# stacks and an ending thread's last instructions, libc's, beside htl; and
# the wait pt-join.c and setitimer.c share.
ifeq ($(subdir),htl)
routines += joist-stack
endif

# The task's address reservations (joist-mem.c, which includes joist-vm.c):
# one table in a program, as the name table.
ifeq ($(subdir),mach)
routines += joist-mem
endif
ifeq ($(subdir),elf)
sysdep-rtld-routines += joist-mem
endif
# A static program's first vm_allocate comes before its IFUNCs are
# resolved: no library calls the compiler makes up of its loops.
CFLAGS-joist-mem.c += -fno-builtin
# And the pid asked for at start-up (joist-special.c), the same way.
CFLAGS-joist-special.c += -fno-builtin

# malloc: no dynamic mmap threshold (glibc-patches/0013; Phase 5 exit, the
# owner's choice of 2026-11-20).  The main arena's break is a region of at
# most 8 MiB, its frames taken as it grows (brk.c): large blocks stay
# mmap'd and go back to mm when freed, instead of moving into the main
# arena past the break, where malloc never gives them back.
ifeq ($(subdir),malloc)
CFLAGS-malloc.c += -DMALLOC_NO_DYN_THRESHOLD=1
endif

# A new task made, filled and started (joist-exec.c; Phase 7 step 7):
# execve's (hurdexec.c, Joist's copy) and posix_spawn's (spawni.c).
ifeq ($(subdir),hurd)
routines += joist-exec
endif
# hurdexec.c includes htl's pt-internal.h, which includes sem_t-align.h, a
# header csu/ generates into the build's root, and hurd/ is made before
# csu/: a build from nothing stopped at hurdexec.o (found by Phase 7 step
# 8's fresh build; a work directory that had the header from an earlier
# build did not show it).  hurd/ generates it too, from csu's file.
ifeq ($(subdir),hurd)
gen-as-const-headers += sem_t-align.sym
vpath sem_t-align.sym $(..)csu
endif

# Where a fork's time goes (joist-forktime.h; Phase 7 step 7, the design's
# item 10): `make JOIST_FORK_TIMING=yes' builds the stamps in.  Off by
# default: not a line of code.
ifeq ($(JOIST_FORK_TIMING),yes)
CFLAGS-_Fork.c += -DJOIST_FORK_TIMING
CFLAGS-_exit.c += -DJOIST_FORK_TIMING
CFLAGS-joist-stack.c += -DJOIST_FORK_TIMING
endif

# Client-side recovery, the skeleton (joist-recover.c; Phase 7 step 8):
# the records of the open descriptions, the classification of the RPCs
# (rpc-class.def) and the entry point, libc's, beside the descriptors.
ifeq ($(subdir),hurd)
routines += joist-recover
endif
# Where an RPC on a descriptor, or on the current or the root directory,
# finds its server gone: the hooks of hurd/fd.h's _hurd_fd_error and of
# hurdinit.c's _hurd_ports_use (glibc-patches/0014) are the module's, in
# every file that has them.
CPPFLAGS += -D_HURD_FD_SERVER_GONE=__joist_recover_fd \
	    -D_HURD_PORT_SERVER_GONE=__joist_recover_port
# Everywhere else (Phase 7 step 9; the owner's answer 5 to step 8): an RPC
# on a port a call looked up itself (mkdir, unlink, rename and their like:
# the directory split off the name) that finds its server gone gives EIO
# from __hurd_fail, not the Hurd's EIEIO (glibc-patches/0015's hook), as
# the two hooks above do for a descriptor's and a directory's.
CPPFLAGS += -D_HURD_FAIL_SERVER_GONE=EIO

# Every routine MIG generated a stub for has a line in rpc-class.def, and
# every line a stub; and docs/rpc-idempotency.md says the same
# (rpc-class-check.sh; JOIST_RPC_DOC names the document, which is not in
# glibc's source: tools/phase5/glibc-cross.sh sets it, and without it that
# half is left to glibc/test).  Unclassified is a build error: the check
# runs before joist-recover.c is compiled, every time, once hurd's stubs
# are generated (mach's are: its directory is built first).
ifeq ($(subdir),hurd)
.PHONY: joist-rpc-class-check
joist-rpc-class-check: $(patsubst %,$(objpfx)%.c,$(filter RPC_%,$(routines)))
	$(SHELL) $(..)sysdeps/joist/rpc-class-check.sh \
	  $(..)sysdeps/joist/rpc-class.def $(objpfx) $(common-objpfx)mach
$(foreach o,$(all-object-suffixes),$(objpfx)joist-recover$o): \
  | joist-rpc-class-check
endif
