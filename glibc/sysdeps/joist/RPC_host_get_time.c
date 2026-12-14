/* host_get_time on Joist (Phase 7 step 5): the Hurd's getitimer and
   setitimer read the time with it, and Joist has no Mach host to ask.
   The kernel's clock, as clock_gettime's.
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

#include <mach.h>
#include <mach/time_value.h>
#include "joist-sys.h"
#include "joist-thread.h"

kern_return_t
__host_get_time (host_t host, time_value_t *tv)
{
  if (host != JOIST_SLOT_HOST)
    return KERN_INVALID_ARGUMENT;
  uint64_t ns;
  __joist_clock (&ns, NULL);
  tv->seconds = ns / 1000000000u;
  tv->microseconds = (ns % 1000000000u) / 1000u;
  return KERN_SUCCESS;
}
weak_alias (__host_get_time, host_get_time)
