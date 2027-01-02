// SPDX-License-Identifier: GPL-3.0-only
/* memlimit.c - for the host tests' mutation runs (user/stubfs/test,
 * user/procstub/test, user/execstub/test, glibc/test, model/test: their
 * mutate.sh; tools/mig-test/run.sh's mutated joistmig).
 * Each mutant's test runs under a limit of its address space (ulimit -v),
 * so that a mutant which makes the code or its test ask for memory
 * without bound is stopped by the limit and not by the host's memory. A
 * test stopped so has not shown that it catches the mutant: mutate.sh
 * must tell it from one that a check caught.
 *
 * Linked into a mutant's test with
 *     -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc
 * (the Makefiles' MEMLIMIT, set by mutate.sh alone), it says on the
 * standard error, once, when an allocation is refused for want of memory:
 *     memlimit: over the memory limit (malloc of N bytes refused)
 * with what the test had printed until then written out first, so that
 * the line's place in the output is its place in time. The allocation
 * then returns NULL as it would have. mutate.sh counts a mutant "over the
 * memory limit" if that line comes before any failed check.
 *
 * What it sees: malloc, calloc and realloc called by the test and by the
 * code under test. What it doesn't: an allocation made inside libc
 * (strdup, stdio's buffers) or a stack that grows; none of the tests grows
 * by those. */
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void *__wrap_malloc(size_t n);
void *__wrap_calloc(size_t n, size_t m);
void *__wrap_realloc(void *p, size_t n);

static atomic_flag said = ATOMIC_FLAG_INIT;

static void refused(const char *what, size_t n, size_t m)
{
    if (atomic_flag_test_and_set(&said)) {
        return;
    }
    int e = errno;
    char line[160];
    int len = m == 1 ? snprintf(line, sizeof line, "memlimit: over the memory limit (%s of %zu bytes refused)\n", what, n)
                     : snprintf(line, sizeof line, "memlimit: over the memory limit (%s of %zu times %zu bytes refused)\n",
                                what, n, m);
    fflush(stdout);
    if (len > 0 && write(2, line, (size_t)len) < 0) {
        /* (nothing to do about it) */
    }
    errno = e;
}

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p == NULL && n != 0 && errno == ENOMEM) {
        refused("malloc", n, 1);
    }
    return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
    void *p = __real_calloc(n, m);
    if (p == NULL && n != 0 && m != 0 && errno == ENOMEM) {
        refused("calloc", n, m);
    }
    return p;
}

void *__wrap_realloc(void *q, size_t n)
{
    void *p = __real_realloc(q, n);
    if (p == NULL && n != 0 && errno == ENOMEM) {
        refused("realloc", n, 1);
    }
    return p;
}
