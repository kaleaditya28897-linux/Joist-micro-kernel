/* Joist: what the stubs of the Hurd's interruptible interfaces include
   (MIG's INTR_INTERFACE: io, fs, socket and the rest; Phase 7 step 5, the
   design's item 3).  The Hurd's intr-rpc.h makes their mach_msg
   _hurd_intr_rpc_mach_msg; on Joist a stub's message goes by
   joist_mig_call, which becomes the interruptible call
   (sysdeps/joist/joist-mig.c's __joist_mig_intr_call): the port recorded
   as the thread's intr_port, the RPC ended by a signal sent again or
   EINTR.  Every other stub's call can't be ended by a signal, as on the
   Hurd.
   Copyright (C) 2026 Aditya Kale.
   This file is part of the GNU C Library.

   The GNU C Library is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 2.1 of the License, or (at your option) any later version.

   The GNU C Library is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the GNU C Library; if not, see
   <https://www.gnu.org/licenses/>.  */

#ifndef _INTR_RPC_H
#define _INTR_RPC_H 1

#include <hurd/signal.h>
#include <joist_mig.h>

extern int __joist_mig_intr_call (uint32_t port, struct joist_mig_msg *m);
#ifdef rtld_hidden_proto
rtld_hidden_proto (__joist_mig_intr_call)
#endif

#undef joist_mig_call
#define joist_mig_call __joist_mig_intr_call

#endif
