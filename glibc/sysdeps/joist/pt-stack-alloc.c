/* Allocate a new stack.  Mach version (Joist's copy of
   sysdeps/mach/htl/pt-stack-alloc.c: a resource shortage is EAGAIN; a
   stack is never executable; an idle stack, which an ended thread left,
   is used again first: Phase 7 step 5, part 2, joist-stack.h).
   Copyright (C) 2000-2026 Free Software Foundation, Inc.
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
   License along with the GNU C Library;  if not, see
   <https://www.gnu.org/licenses/>.  */

#include <errno.h>

#include <mach.h>

#include <pt-internal.h>
#include <ldsodefs.h>
#include "joist-stack.h"

/* Allocate a new stack of size STACKSIZE.  If successful, store the
   address of the newly allocated stack in *STACKADDR and return 0.
   Otherwise return an error code (EINVAL for an invalid stack size,
   EAGAIN if the system lacked the necessary resources to allocate a
   new stack).  */
int
__pthread_stack_alloc (void **stackaddr, size_t stacksize)
{
  error_t err;
  vm_prot_t prot = VM_PROT_READ | VM_PROT_WRITE;

  /* Joist: never executable, whatever dl_stack_prot_flags says (the
     Hurd's file asks for PROT_EXEC then).  Joist's vm_map refuses memory
     both writable and executable (W^X), and the flags are still the
     machine's default, executable, when the first threads are made: the
     signal thread's stack is asked for by _hurdsig_init, before
     _dl_non_dynamic_init has read the program's PT_GNU_STACK (Phase 7
     step 4 found pthread_create failing there; step 5).  */

  /* Joist: an idle stack of this size (whole pages, as vm_map makes it),
     its thread off it: no map, and none of a new stack's first page
     faults.  Not cleared, as nptl's are not.  Its guard is what its last
     thread had: pt-setup.c changes it if this thread's differs.  */
  size_t size = __joist_stack_size (0, stacksize);
  void *kept = __joist_stack_take (size);
  if (kept != NULL)
    {
      *stackaddr = kept;
      return 0;
    }

  err = __vm_map (__mach_task_self (), (vm_offset_t *) stackaddr,
		  stacksize, 0, TRUE, MEMORY_OBJECT_NULL, 0, FALSE,
		  prot, VM_PROT_ALL, VM_INHERIT_COPY);
  /* Joist: no room in mm (its regions, or its pages), or in libc's own
     table: every idle stack is unmapped and the map tried once more.  */
  if ((err == KERN_NO_SPACE || err == KERN_RESOURCE_SHORTAGE)
      && __joist_stack_flush () != 0)
    err = __vm_map (__mach_task_self (), (vm_offset_t *) stackaddr,
		    stacksize, 0, TRUE, MEMORY_OBJECT_NULL, 0, FALSE,
		    prot, VM_PROT_ALL, VM_INHERIT_COPY);

  /* Joist: mm out of regions or memory is EAGAIN too, as POSIX has it
     (the owner's choice, 2026-11-12; the Hurd passes it through).  */
  if (err == KERN_NO_SPACE || err == KERN_RESOURCE_SHORTAGE)
    err = EAGAIN;
  return err;
}
libc_hidden_def (__pthread_stack_alloc)
