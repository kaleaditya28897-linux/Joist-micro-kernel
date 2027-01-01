// SPDX-License-Identifier: GPL-3.0-only
/* Host tests of a signal's code between processes (../sysdeps/joist/
 * joist-sigcode.h; Phase 7 step 9's follow-up): the code kill sends has
 * its sender's pid and nothing else is taken for one; SIGCHLD's code from
 * the process server (step 6) is read as before; every code that names
 * nobody stays itself. The part that is libc's (kill.c sending it,
 * trampoline.c and sigtimedwait.c filling a siginfo_t from it) is
 * glibctest's `signals' mode and the exit program, on Joist. */
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include "joist-sigcode.h"

static unsigned checks, failed;
#define CHECK(c) do { \
    checks++; \
    if (!(c)) { failed++; printf("test-sigcode: %s:%d: failed: %s\n", __FILE__, __LINE__, #c); } \
} while (0)

/* A code as the receiver has it: msg_sig_post's 32 bits taken as an int
 * and widened (hurdsig.c's _S_msg_sig_post). */
static long int received(uint32_t sent)
{
    return (long int)(int)sent;
}

/* procstub's chld_code (user/procstub/procstub.c), for the round trip. */
static uint32_t chld_code(int code, int status, int32_t pid)
{
    uint32_t p = pid > 0 && pid < (1 << 19) ? (uint32_t)pid : 0;
    return (uint32_t)(code & 0xf) | (uint32_t)(status & 0xff) << 4 | p << 12;
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

int main(void)
{
    /* The numbers the header takes for glibc's (this host's are the
     * same as the Hurd's for these). */
    CHECK(SI_USER == 0 && CLD_EXITED == JOIST_SIGCODE_CLD_FIRST && CLD_CONTINUED == JOIST_SIGCODE_CLD_LAST);

    /* kill's code: the sender's pid, back as it went, for the least pid,
     * the largest that fits and some between; never 0 (SI_USER itself),
     * never positive (a fault's or SIGCHLD's), never SI_ASYNCIO to
     * SI_QUEUE (-4 to -1). */
    static const int32_t pids[] = {1, 2, 3, 100, 4095, 4096, 0x7ffff, 0x80000, 0x12345678, 0x3ffffffe, 0x3fffffff};
    for (unsigned i = 0; i < sizeof pids / sizeof pids[0]; i++) {
        uint32_t sent = joist_sigcode_kill(pids[i]);
        long int code = received(sent);
        CHECK(sent == (0x80000000u | (uint32_t)pids[i]));
        CHECK(code == (long int)INT_MIN + pids[i] && code < -4);
        CHECK(joist_sigcode_kill_pid(code) == pids[i]);
        CHECK(joist_sigcode_plain(code) == 0);
        int c = -7, st = -7;
        int32_t pid = -7;
        CHECK(!joist_sigcode_chld(code, &c, &st, &pid) && c == -7 && st == -7 && pid == -7);
    }
    /* A sender with no pid that fits sends SI_USER and nobody. */
    static const int32_t nopids[] = {0, -1, -2, INT32_MIN, 0x40000000, 0x40000001, INT32_MAX};
    for (unsigned i = 0; i < sizeof nopids / sizeof nopids[0]; i++) {
        CHECK(joist_sigcode_kill(nopids[i]) == 0);
    }

    /* Codes that name nobody: themselves, and no sender. 0 (SI_USER with
     * no pid: a sender of another libc, hurd_sig_post), the negative
     * SI_ codes, a fault's, a signal's number (raise, pthread_kill),
     * SIGCHLD's, the ends of the int. */
    static const long int plain[] = {0,          -1,         -2,         -3,        -4,        -5,       -1000,
                                     -0x40000000L, 1,          2,          3,         6,         20,       64,
                                     0x7fffffffL, 0x40000000L, 0x3fffffffL, 0x12345L,  0x7ffff031L};
    for (unsigned i = 0; i < sizeof plain / sizeof plain[0]; i++) {
        CHECK(joist_sigcode_kill_pid(plain[i]) == 0);
        CHECK(joist_sigcode_plain(plain[i]) == plain[i]);
    }
    /* Bit 31 and bit 30 both set is no kill's (the SI_ codes live
     * there); bit 31 set alone with no pid is none either; a long that
     * is no int's value is none (nothing sends one). */
    CHECK(joist_sigcode_kill_pid(received(0xc0000002u)) == 0 && joist_sigcode_kill_pid(received(0xffffffffu)) == 0);
    CHECK(joist_sigcode_kill_pid(received(0x80000000u)) == 0 && joist_sigcode_plain(received(0x80000000u)) == (long int)INT_MIN);
    CHECK(joist_sigcode_kill_pid(0x80000002L) == 0 && joist_sigcode_plain(0x80000002L) == 0x80000002L);
    CHECK(joist_sigcode_kill_pid((long int)0x100000000LL + 5) == 0);
    CHECK(joist_sigcode_kill_pid(-(long int)0x100000000LL + (long int)INT_MIN + 5) == 0);
    /* The first and last codes that are kill's, and their neighbours. */
    CHECK(joist_sigcode_kill_pid((long int)INT_MIN + 1) == 1 && joist_sigcode_kill_pid((long int)INT_MIN) == 0);
    CHECK(joist_sigcode_kill_pid(-0x40000001L) == 0x3fffffff && joist_sigcode_kill_pid(-0x40000000L) == 0);

    /* SIGCHLD's code from procstub: its three parts back; a pid past its
     * bits is "not known"; a code whose low bits are no CLD_ code, or
     * that isn't positive, is none. */
    for (int code = -1; code <= 16; code++) {
        static const int statuses[] = {0, 1, 3, 9, 19, 127, 255};
        static const int32_t cpids[] = {0, 2, 3, 4097, 0x7ffff, 0x80000, 0x3fffffff};
        for (unsigned s = 0; s < sizeof statuses / sizeof statuses[0]; s++) {
            for (unsigned p = 0; p < sizeof cpids / sizeof cpids[0]; p++) {
                long int got = received(chld_code(code, statuses[s], cpids[p]));
                int c = -7, st = -7;
                int32_t pid = -7;
                int r = joist_sigcode_chld(got, &c, &st, &pid);
                if ((code & 0xf) >= CLD_EXITED && (code & 0xf) <= CLD_CONTINUED) {
                    CHECK(r == 1 && c == (code & 0xf) && st == statuses[s]);
                    CHECK(pid == (cpids[p] >= 2 && cpids[p] <= 0x7ffff ? cpids[p] : -1));
                } else {
                    CHECK(r == 0 && c == -7 && st == -7 && pid == -7);
                }
                /* (and it is never a kill's: it is positive) */
                CHECK(got >= 0 && joist_sigcode_kill_pid(got) == 0 && joist_sigcode_plain(got) == got);
            }
        }
    }
    int c = -7, st = -7;
    int32_t pid = -7;
    CHECK(!joist_sigcode_chld(0, &c, &st, &pid) && !joist_sigcode_chld(-1, &c, &st, &pid) && !joist_sigcode_chld(7, &c, &st, &pid));
    CHECK(!joist_sigcode_chld((long int)INT_MIN + 1, &c, &st, &pid) && !joist_sigcode_chld(0x100000001L, &c, &st, &pid));
    CHECK(c == -7 && st == -7 && pid == -7);

    /* Any 32 bits received: at most one reading; a kill's exactly when
     * bit 31 is set, bit 30 clear and a pid is there, and then sending
     * that pid gives the same bits. */
    for (unsigned i = 0; i < 2000000; i++) {
        uint32_t sent = i < 64 ? (uint32_t)i << 26 | (i & 3) : rnd() % 4 == 0 ? 0x80000000u | (rnd() & 0x3fffffffu) : rnd();
        long int code = received(sent);
        int32_t who = joist_sigcode_kill_pid(code);
        int is_kill = (sent >> 30) == 2 && (sent & 0x3fffffffu) != 0;
        CHECK(is_kill ? who == (int32_t)(sent & 0x3fffffffu) && joist_sigcode_kill(who) == sent : who == 0);
        CHECK(joist_sigcode_plain(code) == (is_kill ? 0 : code));
        c = st = -7;
        pid = -7;
        int chld = joist_sigcode_chld(code, &c, &st, &pid);
        CHECK(!(chld && who != 0));
        CHECK(chld == ((sent >> 31) == 0 && (sent & 0xf) >= 1 && (sent & 0xf) <= 6));
        if (failed > 20) {
            break;
        }
    }
    printf("test-sigcode: %u checks, %u failed\n", checks, failed);
    return failed != 0;
}
