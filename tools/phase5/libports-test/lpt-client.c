/* SPDX-License-Identifier: GPL-3.0-only */
/* lpt-client.c - libports' test's client in a task of its own (Phase 7
 * step 4, part 2; the owner's answer of 2026-12-11). tst-libports.c is
 * one task, its servers and its clients its threads. With one name per
 * port (glibc's joist-names.c) a right to one of its own ports that comes
 * back to it is the receive right's name: when the test destroys the port
 * the name is dead, send references and all (Mach's rule), and a call on
 * it is MACH_SEND_INVALID_DEST at the caller's end, never the server's
 * answer. The test's destroyed-port and destroyed-alias checks are of the
 * server's answer (EOPNOTSUPP), so the rights they call on are held here,
 * where they are send rights to another task's ports.
 *
 * This program does what the test tells it (lptc.defs): it is given the
 * test's root object once, gets rights from it (lpt_make, lpt_alias,
 * lpt_alias_n) into numbered places, calls lpt_add on them, drops them.
 * It decides nothing and checks nothing: every check stays in the test.
 *
 * How the two meet, with no exec server and no fork: user/glibcroot built
 * with GT_FS starts a "stub" before the program and gives the program the
 * port the stub hands it (stubreg.defs) as its root and working
 * directories. Here this program is that stub and the test the program:
 * the test's getcrdir() is this program's port. Nothing in either is a
 * filesystem; any other request to this port is answered MIG_BAD_ID.
 * tools/phase5/libports-test.sh builds it as OUT/client/stubfs.elf, the
 * name glibc-tests-run.sh's GT_STUBFS takes. The root's arguments to a
 * stub (stubfs's archive) are ignored. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <hurd.h>
#include <hurd/ports.h>
#include <mach.h>
#include <stdio.h>
#include <string.h>
#include "lpt_U.h"
#include "lptc_S.h"
#include "stubreg_U.h"

#define STUBREG_FS 1 /* stubreg.defs: the port the program gets as its root */
#define SLOTS      8

int lptc_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static mach_port_t root = MACH_PORT_NULL;
static mach_port_t held[SLOTS];

kern_return_t S_lptc_root(mach_port_t client, mach_port_t r)
{
    if (MACH_PORT_VALID(root)) {
        mach_port_deallocate(mach_task_self(), root);
    }
    root = r;
    return 0;
}

/* SLOT free for a right, and a root to ask. */
static kern_return_t place(int slot)
{
    if (slot < 0 || slot >= SLOTS || !MACH_PORT_VALID(root)) {
        return EINVAL;
    }
    return MACH_PORT_VALID(held[slot]) ? EBUSY : 0;
}

kern_return_t S_lptc_make(mach_port_t client, int id, int slot, int *r)
{
    kern_return_t e = place(slot);
    if (!e) {
        *r = lpt_make(root, id, &held[slot]);
    }
    return e;
}

kern_return_t S_lptc_alias(mach_port_t client, int id, int slot, int *r)
{
    kern_return_t e = place(slot);
    if (!e) {
        *r = lpt_alias(root, id, &held[slot]);
    }
    return e;
}

kern_return_t S_lptc_alias_n(mach_port_t client, int id, int n, int slot, int *r)
{
    kern_return_t e = place(slot);
    if (!e) {
        *r = lpt_alias_n(root, id, n, &held[slot]);
    }
    return e;
}

kern_return_t S_lptc_add(mach_port_t client, int slot, int a, int b, int *r, int *c)
{
    if (slot < 0 || slot >= SLOTS || !MACH_PORT_VALID(held[slot])) {
        return EINVAL;
    }
    *c = 0;
    *r = lpt_add(held[slot], a, b, c);
    return 0;
}

kern_return_t S_lptc_drop(mach_port_t client, int slot, int *r)
{
    if (slot < 0 || slot >= SLOTS || !MACH_PORT_VALID(held[slot])) {
        return EINVAL;
    }
    *r = mach_port_deallocate(mach_task_self(), held[slot]);
    held[slot] = MACH_PORT_NULL;
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct port_class *cls = ports_create_class(NULL, NULL);
    struct port_bucket *bucket = ports_create_bucket();
    struct port_info *pi = NULL;
    if (cls == NULL || bucket == NULL || ports_create_port(cls, bucket, sizeof *pi, &pi) != 0) {
        printf("lpt-client: no class, bucket or port\n");
        return 1;
    }
    mach_port_t boot = MACH_PORT_NULL;
    error_t err = task_get_bootstrap_port(mach_task_self(), &boot);
    if (err || !MACH_PORT_VALID(boot)) {
        printf("lpt-client: no bootstrap port\n");
        return 1;
    }
    err = stub_register(boot, STUBREG_FS, ports_get_right(pi));
    ports_port_deref(pi);
    if (err) {
        printf("lpt-client: stub_register: %s\n", strerror(err));
        return 1;
    }
    ports_manage_port_operations_one_thread(bucket, lptc_server, 0);
    return 0;
}
