/* SPDX-License-Identifier: GPL-3.0-only */
/* joistmig.c - MIG's Joist mode (Phase 5 step 6; docs/phase5-plan.md, "Step
 * 6: the design"). Joist's own file beside GNU MIG's, which are unchanged:
 * the same parser and type system (a .defs is read exactly as MIG reads
 * it), the same user and server headers (prototypes don't depend on the
 * transport), and new user stubs and a server demuxer that speak Joist's
 * IPC through user/lib/joist_mig.h.
 *
 *   joistmig [-prefix P] [-subrprefix S] -user U.c -header U.h
 *            -server S.c -sheader S.h [-test T.c] < preprocessed.defs
 *
 * A routine passing more than 2 rights, or an array of them, or pure
 * out-of-line data, isn't carried (the design: Phases 7-8): both of its
 * stubs answer MIG_BAD_ARGUMENTS. -test T.c also writes the host's
 * round-trip test server and client for the interface (tools/mig-test).
 *
 * Generated-code exception (the owner's decision, 2026-11-06): the code
 * joistmig writes out, including the parts of it copied from this file,
 * is not covered by this file's licence. It is under the licence of the
 * .defs it was made from (the Hurd's: GPL-2.0-or-later; glibc's:
 * LGPL-2.1-or-later), as GNU MIG's and Bison's output are. joistmig itself
 * stays GPL-3.0-only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "error.h"
#include "global.h"
#include "message.h"
#include "routine.h"
#include "statement.h"
#include "utils.h"
#include "write.h"

extern int yyparse(void);
extern void LookNormal(void);

#define JOIST_CAPS 2 /* capabilities a message carries (decision 0001) */

static const char *test_name; /* -test: the round-trip test's file */

static FILE *out_open(const char *name)
{
    /* MIG's more_global makes a file named /dev/null NULL: not written. */
    if (name == NULL) {
        name = "/dev/null";
    }
    FILE *f = fopen(name, "w");
    if (f == NULL) {
        fatal("can't write %s", name);
    }
    return f;
}

/* ---- what an argument is, on the wire ---- */

enum wire { W_NONE, W_FIXED, W_VAR, W_STRING, W_PORT, W_BAD };

static int is_port(const ipc_type_t *it)
{
    return MACH_MSG_TYPE_PORT_ANY(it->itInName) || MACH_MSG_TYPE_PORT_ANY(it->itOutName) ||
           it->itInName == (u_int)MACH_MSG_TYPE_POLYMORPHIC || it->itInName == MACH_MSG_TYPE_PORT_NAME;
}

/* Arrays of ports carried as numbers (Phase 7 step 7, the design's item 1):
 * the two calls that start a program name the ports of the *new* task, by
 * their slots there, which the caller filled itself (0034's builder); no
 * right travels in the message, and the receiver holds nothing by them.
 * Nowhere else is an array of rights carried. */
static const struct {
    const char *routine;
    const char *param;
} names_arrays[] = {
    {"file_exec_paths", "fdarray"},      {"file_exec_paths", "portarray"},
    {"file_exec_paths", "deallocnames"}, {"file_exec_paths", "destroynames"},
    {"exec_exec_paths", "dtable"},       {"exec_exec_paths", "portarray"},
    {"exec_exec_paths", "deallocnames"}, {"exec_exec_paths", "destroynames"},
};

static int names_array(const argument_t *a)
{
    if (a->argRoutine == rtNULL) {
        return 0;
    }
    for (size_t i = 0; i < sizeof names_arrays / sizeof names_arrays[0]; i++) {
        if (strcmp(a->argRoutine->rtName, names_arrays[i].routine) == 0 &&
            strcmp(a->argName, names_arrays[i].param) == 0) {
            return 1;
        }
    }
    return 0;
}

static enum wire wire_of(const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    switch (akIdent(a->argKind)) {
    case akeNormal:
        break;
    default:
        return W_NONE; /* counts, polys, deallocs, the return code, the ports
                        * the call itself carries: with their owners */
    }
    if (it->itString) {
        return W_STRING;
    }
    if (it->itVarArray || it->itIndefinite) {
        if (it->itElement != NULL && is_port(it->itElement) && !names_array(a)) {
            return W_BAD; /* an array of rights */
        }
        if (a->argCount == NULL || a->argCount->argMultiplier > 1) {
            return W_BAD;
        }
        return W_VAR;
    }
    if (!it->itInLine) {
        return W_BAD; /* out of line, not indefinite */
    }
    if (is_port(it)) {
        return it->itNumber == 1 ? W_PORT : W_BAD;
    }
    return W_FIXED;
}

static int is_in(const argument_t *a)
{
    return akCheck(a->argKind, akbSend) != 0;
}

static int is_out(const argument_t *a)
{
    return akCheck(a->argKind, akbReturn) != 0;
}

/* Whether the routine can be carried: at most 2 rights each way, nothing
 * this mode doesn't carry. */
static int carried(const routine_t *rt)
{
    int in = 0;
    int out = 0;
    if (rt->rtReturn != rt->rtRetCode) {
        return 0; /* a function's typed return: none in the Hurd's interfaces */
    }
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        enum wire w = wire_of(a);
        if (w == W_BAD) {
            return 0;
        }
        if (w == W_PORT) {
            in += is_in(a);
            out += is_out(a);
        }
    }
    return in <= JOIST_CAPS && out <= JOIST_CAPS;
}

/* ---- arrays through the caller's windows (decision 0032; Phase 5 step 9) ----
 *
 * An in array that doesn't fit in line goes through the client's read
 * window. An out array goes through its write window, sized before the
 * call: by the routine's own bound where it says how much it asks for
 * (docs/phase5-data/step9-dealloc/, the `argument' bounds), otherwise by
 * JOIST_MIG_OUT_DEFAULT (the owner's choice, 2026-11-16, 0032's open
 * question): a result past it is refused, never cut short. */
struct bound {
    const char *routine, *param; /* the out array */
    const char *by;              /* the in argument that bounds it, in elements */
    int zero_none;               /* by 0 means no bound ("everything") */
    int may_lower;               /* the routine may return less than asked: a bound past
                                  * JOIST_MIG_WINDOW_MAX is lowered to it (a short read) */
};

static const struct bound bounds[] = {
    {"io_read", "data", "amount", 0, 1},
    {"socket_recv", "data", "amount", 0, 1},
    {"dir_readdir", "data", "bufsiz", 1, 0},
};

/* The bound of rt's out array a, and the argument giving it: NULL if none. */
static const struct bound *bound_of(const routine_t *rt, const argument_t *a, const argument_t **by)
{
    if (!is_out(a) || wire_of(a) != W_VAR || !a->argByReferenceUser ||
        !akCheck(a->argKind, akbUserArg)) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof bounds / sizeof bounds[0]; i++) {
        if (strcmp(rt->rtName, bounds[i].routine) != 0 || strcmp(a->argName, bounds[i].param) != 0) {
            continue;
        }
        for (const argument_t *b = rt->rtArgs; b != argNULL; b = b->argNext) {
            if (strcmp(b->argName, bounds[i].by) == 0 && is_in(b) && wire_of(b) == W_FIXED &&
                !b->argByReferenceUser && akCheck(b->argKind, akbUserArg)) {
                if (by != NULL) {
                    *by = b;
                }
                return &bounds[i];
            }
        }
    }
    return NULL;
}

/* Whether a is an out array the client receives into memory of its own:
 * one the write window may carry (with a bound, or the default). */
static int out_array(const argument_t *a)
{
    return is_out(a) && wire_of(a) == W_VAR && a->argByReferenceUser && akCheck(a->argKind, akbUserArg);
}

static int win_out(const routine_t *rt, const argument_t *a)
{
    (void)rt;
    return out_array(a);
}

/* Whether a client stub of rt has windows to set up. */
static int windowed(const routine_t *rt)
{
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if ((is_in(a) && wire_of(a) == W_VAR) || win_out(rt, a)) {
            return 1;
        }
    }
    return 0;
}

/* The most bytes argument b can take in a body, at its smallest for an
 * array (the count and an offset, in a window): what is kept free for it by
 * an array that goes before it. server: the server's types. */
static void worst(FILE *f, const routine_t *rt, const argument_t *b, int server)
{
    const ipc_type_t *it = b->argType;
    const char *t = server ? FetchServerType(it) : FetchUserType(it);
    switch (wire_of(b)) {
    case W_FIXED:
        fprintf(f, " + joist_mig_align(sizeof (%s))", t);
        break;
    case W_STRING:
        fprintf(f, " + 8u + joist_mig_align(sizeof (%s))", t);
        break;
    case W_VAR:
        /* an in array, or an out array's slice words: 16; an out array that
         * can't be windowed: its count at least */
        fprintf(f, is_in(b) || win_out(rt, b) ? " + 16u" : " + 8u");
        break;
    default:
        break;
    }
}

/* The bytes to keep free after a's place in the request (client) or the
 * reply (server): every later argument's most. */
static void reserve_after(FILE *f, const routine_t *rt, const argument_t *a, int reply)
{
    fprintf(f, "(0u");
    for (const argument_t *b = a->argNext; b != argNULL; b = b->argNext) {
        if (reply ? is_out(b) && akCheck(b->argKind, akbServerArg)
                  : is_in(b) || win_out(rt, b)) {
            worst(f, rt, b, reply);
        }
    }
    fprintf(f, ")");
}

/* The bytes every other out argument of rt may take in the reply: an out
 * array whose bound fits beside them is never windowed. */
static void reserve_others(FILE *f, const routine_t *rt, const argument_t *a)
{
    fprintf(f, "(0u");
    for (const argument_t *b = rt->rtArgs; b != argNULL; b = b->argNext) {
        if (b != a && is_out(b) && akCheck(b->argKind, akbUserArg)) {
            worst(f, rt, b, 0);
        }
    }
    fprintf(f, ")");
}

/* A user-side argument's value, and its pointer when passed by reference. */
static void uval(FILE *f, const argument_t *a)
{
    fprintf(f, a->argByReferenceUser ? "(*%s)" : "%s", a->argVarName);
}

/* ---- the user stubs ---- */

static const char *elem(const argument_t *a);

static void user_put(FILE *f, const routine_t *rt, const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\tif (joist_mig_put(&jm_b, &");
        uval(f, a);
        fprintf(f, ", sizeof (%s)) != 0)\n\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n", FetchUserType(it));
        break;
    case W_STRING:
        fprintf(f, "\t{\n\t\tuint64_t jm_n = strnlen(%s, sizeof (%s));\n", a->argVarName, FetchUserType(it));
        fprintf(f, "\t\tif (jm_n == sizeof (%s))\n\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n", FetchUserType(it));
        fprintf(f, "\t\tjm_n++;\n\t\tif (joist_mig_put(&jm_b, &jm_n, 8) != 0 || joist_mig_put(&jm_b, %s, jm_n) != 0)\n",
                a->argVarName);
        fprintf(f, "\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n\t}\n");
        break;
    case W_VAR: {
        const argument_t *c = a->argCount;
        fprintf(f, "\t{\n\t\tuint64_t jm_n = ");
        uval(f, c);
        fprintf(f, ";\n");
        if (it->itNumber != 0 && !it->itIndefinite) {
            fprintf(f, "\t\tif (jm_n > %u)\n\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n", it->itNumber);
        }
        /* In line if it fits with room kept for what follows; else through
         * the read window (0032). */
        fprintf(f, "\t\tif (jm_n == 0 || (jm_n <= JOIST_MIG_WINDOW_MAX / (sizeof (%s)) &&\n", elem(a));
        fprintf(f, "\t\t    8u + joist_mig_align(jm_n * sizeof (%s)) + ", elem(a));
        reserve_after(f, rt, a, 0);
        fprintf(f, " <= joist_mig_room(&jm_b))) {\n");
        fprintf(f, "\t\t\tif (joist_mig_put(&jm_b, &jm_n, 8) != 0 ||\n"
                   "\t\t\t    joist_mig_put(&jm_b, (const void *)(uintptr_t)(");
        uval(f, a);
        fprintf(f, "), jm_n * sizeof (%s)) != 0)\n\t\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n", elem(a));
        fprintf(f, "\t\t} else {\n\t\t\tuint64_t jm_c[2] = {jm_n | JOIST_MIG_OOL, 0};\n");
        fprintf(f, "\t\t\tif (jm_n > JOIST_MIG_WINDOW_MAX / (sizeof (%s)) ||\n", elem(a));
        fprintf(f, "\t\t\t    joist_mig_win_in(&jm_w, (const void *)(uintptr_t)(");
        uval(f, a);
        fprintf(f, "), jm_n * sizeof (%s), &jm_c[1]) != 0 || joist_mig_put(&jm_b, jm_c, 16) != 0)\n", elem(a));
        fprintf(f, "\t\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n\t\t}\n\t}\n");
        break;
    }
    case W_PORT: {
        fprintf(f, "\tif (joist_mig_right(&jm_m, (uint32_t)");
        uval(f, a);
        if (it->itInName == (u_int)MACH_MSG_TYPE_POLYMORPHIC && a->argPoly != argNULL) {
            fprintf(f, ", (int)");
            uval(f, a->argPoly);
        } else {
            fprintf(f, ", %d", (int)it->itInName);
        }
        fprintf(f, ") != 0)\n\t\treturn JOIST_MIG_BAD_ARGUMENTS;\n");
        break;
    }
    default:
        break;
    }
}

/* A variable array's element's C type: its size, whatever the array's own
 * C type is (a pointer, or an address as an integer: pointer_t). Addresses
 * pass through uintptr_t for the same reason. */
static const char *elem(const argument_t *a)
{
    const ipc_type_t *e = a->argType->itElement;
    const char *t = FetchUserType(e);
    if (t != NULL) {
        return t;
    }
    /* A bare MIG type (pointer_t's MACH_MSG_TYPE_BYTE): a C type of its
     * size. */
    static char buf[32];
    switch (e->itTypeSize) {
    case 1:
        return "uint8_t";
    case 2:
        return "uint16_t";
    case 4:
        return "uint32_t";
    case 8:
        return "uint64_t";
    default:
        snprintf(buf, sizeof buf, "uint8_t[%u]", e->itTypeSize);
        return buf;
    }
}

/* After a successful call: the sender's in-line data MIG would have moved. */
static void user_dealloc(FILE *f, const argument_t *a)
{
    if (wire_of(a) != W_VAR || !is_in(a) || a->argDeallocate == d_NO) {
        return;
    }
    fprintf(f, "\tif (");
    if (a->argDeallocate == d_MAYBE && a->argDealloc != argNULL) {
        uval(f, a->argDealloc);
    } else {
        fprintf(f, "1");
    }
    fprintf(f, ")\n\t\tjoist_mig_deallocate((void *)(uintptr_t)(");
    uval(f, a);
    fprintf(f, "), ");
    uval(f, a->argCount);
    fprintf(f, " * sizeof (%s));\n", elem(a));
}

static void user_get(FILE *f, const routine_t *rt, const argument_t *a, int *k, unsigned *slice)
{
    const ipc_type_t *it = a->argType;
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\tif (joist_mig_get(&jm_b, %s, sizeof (%s)) != 0)\n\t\treturn JOIST_MIG_TYPE_ERROR;\n",
                a->argVarName, FetchUserType(it));
        break;
    case W_STRING:
        fprintf(f, "\t{\n\t\tuint64_t jm_n;\n");
        fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0 || jm_n == 0 || jm_n > sizeof (%s) ||\n",
                FetchUserType(it));
        fprintf(f, "\t\t    joist_mig_get(&jm_b, %s, jm_n) != 0 || %s[jm_n - 1] != 0)\n", a->argVarName,
                a->argVarName);
        fprintf(f, "\t\t\treturn JOIST_MIG_TYPE_ERROR;\n\t}\n");
        break;
    case W_VAR: {
        const argument_t *c = a->argCount;
        if (!a->argByReferenceUser) {
            /* A bounded in-line array (MIG's itIndefinite false): the
             * caller's own buffer, *count elements long. As MIG: what fits,
             * the count set to all of them, and MIG_ARRAY_TOO_LARGE if they
             * didn't fit. */
            const char *cref = c->argByReferenceUser ? "*" : "";
            fprintf(f, "\t{\n\t\tuint64_t jm_n;\n");
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0 || jm_n > sizeof jm_b.w / (sizeof (%s)))\n",
                    elem(a));
            fprintf(f, "\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
            fprintf(f, "\t\tif (jm_n > %s%s) {\n", cref, c->argVarName);
            fprintf(f, "\t\t\tif (joist_mig_get(&jm_b, (void *)(uintptr_t)(%s), %s%s * sizeof (%s)) != 0)\n",
                    a->argVarName, cref, c->argVarName, elem(a));
            fprintf(f, "\t\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
            fprintf(f, "\t\t\t%s%s = (mach_msg_type_number_t)jm_n;\n", cref, c->argVarName);
            fprintf(f, "\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n\t\t}\n");
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, (void *)(uintptr_t)(%s), jm_n * sizeof (%s)) != 0)\n",
                    a->argVarName, elem(a));
            fprintf(f, "\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
            fprintf(f, "\t\t%s%s = (mach_msg_type_number_t)jm_n;\n\t}\n", cref, c->argVarName);
            break;
        }
        int wi = win_out(rt, a);
        fprintf(f, "\t{\n\t\tuint64_t jm_n;\n");
        if (wi) {
            /* In line, or in the slice of the write window offered for it. */
            fprintf(f, "\t\tconst void *jm_src = NULL;\n");
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0)\n\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
            fprintf(f, "\t\tif (jm_n & JOIST_MIG_OOL) {\n\t\t\tuint64_t jm_off;\n\t\t\tjm_n &= ~JOIST_MIG_OOL;\n");
            fprintf(f, "\t\t\tif (joist_mig_get(&jm_b, &jm_off, 8) != 0 || jm_n > JOIST_MIG_WINDOW_MAX / (sizeof (%s)) ||\n",
                    elem(a));
            fprintf(f, "\t\t\t    (jm_src = joist_mig_win_result(&jm_w, %uu, jm_off, jm_n * sizeof (%s))) == NULL)\n",
                    *slice, elem(a));
            fprintf(f, "\t\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
            fprintf(f, "\t\t} else if (jm_n > sizeof jm_b.w / (sizeof (%s)))\n\t\t\treturn JOIST_MIG_TYPE_ERROR;\n",
                    elem(a));
            (*slice)++;
        } else {
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0 || jm_n > sizeof jm_b.w / (sizeof (%s)))\n",
                    elem(a));
            fprintf(f, "\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
        }
        fprintf(f, "\t\tif (jm_n > *%s) {\n", c->argVarName);
        fprintf(f, "\t\t\tvoid *jm_p = joist_mig_allocate(jm_n * sizeof (%s));\n", elem(a));
        fprintf(f, "\t\t\tif (jm_p == NULL)\n\t\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n");
        fprintf(f, "\t\t\t*%s = (__typeof__(*%s))(uintptr_t)jm_p;\n\t\t}\n", a->argVarName, a->argVarName);
        if (wi) {
            fprintf(f, "\t\tif (jm_src != NULL) {\n\t\t\tif (jm_n != 0)\n");
            fprintf(f, "\t\t\t\tmemcpy((void *)(uintptr_t)(*%s), jm_src, jm_n * sizeof (%s));\n\t\t} else\n",
                    a->argVarName, elem(a));
        }
        fprintf(f, "\t\tif (joist_mig_get(&jm_b, (void *)(uintptr_t)(*%s), jm_n * sizeof (%s)) != 0)\n",
                a->argVarName, elem(a));
        fprintf(f, "\t\t\treturn JOIST_MIG_TYPE_ERROR;\n");
        fprintf(f, "\t\t*%s = (mach_msg_type_number_t)jm_n;\n\t}\n", c->argVarName);
        break;
    }
    case W_PORT:
        fprintf(f, "\tif (jm_m.ncaps <= %d)\n\t\treturn JOIST_MIG_TYPE_ERROR;\n", *k);
        fprintf(f, "\t*%s = jm_m.cap[%d];\n", a->argVarName, *k);
        if (a->argPoly != argNULL && akCheck(a->argPoly->argKind, akbUserArg)) {
            fprintf(f, "\t*%s = MACH_MSG_TYPE_PORT_SEND;\n", a->argPoly->argVarName);
        }
        (*k)++;
        break;
    default:
        break;
    }
}

/* The slice of jm_bd elements for out array a, offered only if it might
 * not fit in line beside the rest; ends the block user_slices opened. */
static void offer_slice(FILE *f, const routine_t *rt, const argument_t *a)
{
    fprintf(f, "\t\tjoist_mig_win_out(&jm_w, jm_bd * sizeof (%s) + 8u + ", elem(a));
    reserve_others(f, rt, a);
    fprintf(f, " > sizeof jm_b.w ? jm_bd * sizeof (%s) : 0);\n\t}\n", elem(a));
}

/* The write window's slice for each out array (0032), before the request
 * is written: by its bound, whose argument may be lowered, or the default. */
static void user_slices(FILE *f, const routine_t *rt)
{
    int any = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (!out_array(a)) {
            continue;
        }
        any = 1;
        const argument_t *by = argNULL;
        const struct bound *bd = bound_of(rt, a, &by);
        if (bd == NULL) {
            fprintf(f, "\t{\n\t\t/* %s: no bound known: the default */\n", a->argVarName);
            fprintf(f, "\t\tuint64_t jm_bd = JOIST_MIG_OUT_DEFAULT / (sizeof (%s));\n", elem(a));
            offer_slice(f, rt, a);
            continue;
        }
        fprintf(f, "\t{\n\t\t/* %s: at most %s elements%s */\n", a->argVarName, by->argVarName,
                bd->zero_none ? " (0: no bound, so the default)" : "");
        fprintf(f, "\t\tuint64_t jm_bd = (uint64_t)%s;\n", by->argVarName);
        if (bd->zero_none) {
            fprintf(f, "\t\tif (jm_bd == 0)\n\t\t\tjm_bd = JOIST_MIG_OUT_DEFAULT / (sizeof (%s));\n", elem(a));
        }
        fprintf(f, "\t\tif (jm_bd > JOIST_MIG_WINDOW_MAX / (sizeof (%s)))\n", elem(a));
        if (bd->may_lower) {
            fprintf(f, "\t\t\t%s = (__typeof__(%s))(jm_bd = JOIST_MIG_WINDOW_MAX / (sizeof (%s)));\n",
                    by->argVarName, by->argVarName, elem(a));
        } else {
            fprintf(f, "\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n");
        }
        /* Offered only if it might not fit in line beside the rest. */
        offer_slice(f, rt, a);
    }
    if (any) {
        fprintf(f, "\tjoist_mig_win_alloc(&jm_w);\n");
    }
}

/* The message argument of a user stub's call, and for a routine with a
 * waittime, its value in milliseconds. */
static void user_waittime(FILE *f, const routine_t *rt, int timed)
{
    fprintf(f, ", &jm_m");
    if (timed) {
        fprintf(f, ", (uint64_t)(%s)", rt->rtWaitTime->argVarName);
    }
}

static void write_user_routine(FILE *f, const routine_t *rt)
{
    fprintf(f, "\n/* Routine %s */\nmig_external %s %s\n(\n", rt->rtName, ReturnTypeStr(rt), rt->rtUserName);
    WriteList(f, rt->rtArgs, WriteUserVarDecl, akbUserArg, ",\n", "\n");
    fprintf(f, ")\n{\n");
    if (!carried(rt)) {
        fprintf(f, "\t/* Not carried by Joist's IPC yet (more than 2 rights, or an\n"
                   "\t * array of them, or out-of-line data): Phases 7-8. */\n");
        for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
            if (akCheck(a->argKind, akbUserArg)) {
                fprintf(f, "\t(void)%s;\n", a->argVarName);
            }
        }
        fprintf(f, "\treturn JOIST_MIG_BAD_ARGUMENTS;\n}\n");
        return;
    }
    fprintf(f, "\tstruct joist_mig_body jm_b;\n\tuint64_t jm_buf[JOIST_MIG_BUF_WORDS];\n");
    fprintf(f, "\tstruct joist_mig_msg jm_m;\n\tmemset(&jm_m, 0, sizeof jm_m);\n");
    fprintf(f, "\tjm_m.buf = jm_buf;\n\tjm_b.at = jm_b.end = 0;\n");
    int win = windowed(rt);
    if (win) {
        /* Its windows (0032), cleared and freed whenever it returns. */
        fprintf(f, "\tstruct joist_mig_win jm_w __attribute__((cleanup(joist_mig_win_done)));\n");
        fprintf(f, "\tjoist_mig_win_init(&jm_w);\n");
        user_slices(f, rt);
    }
    unsigned slice = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (is_in(a)) {
            user_put(f, rt, a);
        } else if (win_out(rt, a)) {
            fprintf(f, "\t{\n\t\tuint64_t jm_s[2] = {jm_w.out_n[%u], jm_w.out_off[%u]};\n", slice, slice);
            fprintf(f, "\t\tif (joist_mig_put(&jm_b, jm_s, 16) != 0)\n\t\t\treturn JOIST_MIG_ARRAY_TOO_LARGE;\n\t}\n");
            slice++;
        }
    }
    fprintf(f, "\tjm_m.r[0] = %u;\n\tjoist_mig_send(&jm_m, &jm_b);\n", SubsystemBase + rt->rtNumber);
    /* A routine's waittime (MIG's, in milliseconds: an argument, or the
     * .defs' global WaitTime) bounds its Call (Phase 7 step 3, part 2):
     * joist_mig_call_timed, the kernel's Call timeout. */
    int timed = rt->rtWaitTime != argNULL;
    const char *call = timed ? "joist_mig_call_timed" : "joist_mig_call";
    if (win) {
        /* The windows set just before the call, cleared just after it. */
        fprintf(f, "\t{\n\t\tint jm_e = joist_mig_win_open(&jm_w);\n\t\tif (jm_e == 0)\n\t\t\tjm_e = %s((uint32_t)", call);
        uval(f, rt->rtRequestPort);
        user_waittime(f, rt, timed);
        fprintf(f, ");\n\t\tjoist_mig_win_close(&jm_w);\n\t\tif (jm_e != 0)\n\t\t\treturn jm_e;\n\t}\n");
    } else {
        fprintf(f, "\t{\n\t\tint jm_e = %s((uint32_t)", call);
        uval(f, rt->rtRequestPort);
        user_waittime(f, rt, timed);
        fprintf(f, ");\n\t\tif (jm_e != 0)\n\t\t\treturn jm_e;\n\t}\n");
    }
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (is_in(a)) {
            user_dealloc(f, a);
        }
    }
    fprintf(f, "\tif (joist_mig_recv(&jm_m, &jm_b) != 0)\n\t\treturn JOIST_MIG_TYPE_ERROR;\n");
    fprintf(f, "\tif ((kern_return_t)joist_mig_code(&jm_m) != KERN_SUCCESS)\n\t\treturn (kern_return_t)joist_mig_code(&jm_m);\n");
    int k = 0;
    slice = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (is_out(a) && akCheck(a->argKind, akbUserArg)) {
            user_get(f, rt, a, &k, &slice);
        }
    }
    fprintf(f, "\treturn KERN_SUCCESS;\n}\n");
}

/* ---- the server ---- */

/* A server-side argument's name, after "jm_": "a_NAME", never one of the
 * stub's own locals (jm_b, jm_o, jm_r, jm_n, ...), whatever the argument is
 * called (a .defs with an argument "b" had its jm_b clash). */
static const char *svname(const argument_t *a)
{
    return strconcat("a_", a->argVarName);
}

/* Locals and request reads for one server-side argument. */
static void server_in(FILE *f, const routine_t *rt, const argument_t *a, int *k)
{
    const ipc_type_t *it = a->argType;
    const char *st = FetchServerType(it);
    if (akIdent(a->argKind) == akeDealloc && a->argByReferenceServer) {
        /* A `dealloc[]` result: the routine says whether the memory it
         * returns is to be freed after the reply (libdiskfs's dir_readdir
         * sets it for memory it allocated, trans/magic leaves it clear for
         * its own buffer). Clear unless it sets it: a leak, never a free
         * of memory the routine still uses. */
        fprintf(f, "\tboolean_t jm_%sDealloc = 0;\n", svname(a->argParent));
        return;
    }
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\t%s jm_%s;\n", st, svname(a));
        if (is_in(a)) {
            fprintf(f, "\tif (joist_mig_get(&jm_b, &jm_%s, sizeof jm_%s) != 0)\n\t\tgoto bad;\n", svname(a),
                    svname(a));
        } else {
            fprintf(f, "\tmemset(&jm_%s, 0, sizeof jm_%s);\n", svname(a), svname(a));
        }
        break;
    case W_STRING:
        if (is_in(a)) {
            fprintf(f, "\tchar *jm_%s;\n\t{\n\t\tuint64_t jm_n;\n", svname(a));
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0 || jm_n == 0 || jm_n > sizeof (%s) ||\n", st);
            fprintf(f, "\t\t    (jm_%s = joist_mig_ref(&jm_b, jm_n)) == NULL || jm_%s[jm_n - 1] != 0)\n", svname(a),
                    svname(a));
            fprintf(f, "\t\t\tgoto bad;\n\t}\n");
        } else {
            fprintf(f, "\t%s jm_%s;\n\tjm_%s[0] = 0;\n", st, svname(a), svname(a));
        }
        break;
    case W_VAR:
        if (is_in(a)) {
            /* In line, in place in the message; or in the caller's read
             * window (0032): read after the whole request is checked
             * (server_ool_reads), into jm_ool_NAME. */
            fprintf(f, "\t%s jm_%s = 0;\n\tmach_msg_type_number_t jm_%sCnt;\n\t{\n\t\tuint64_t jm_n;\n", st,
                    svname(a), svname(a));
            fprintf(f, "\t\tif (joist_mig_get(&jm_b, &jm_n, 8) != 0)\n\t\t\tgoto bad;\n");
            fprintf(f, "\t\tif (jm_n & JOIST_MIG_OOL) {\n\t\t\tjm_n &= ~JOIST_MIG_OOL;\n");
            fprintf(f, "\t\t\tif (joist_mig_get(&jm_b, &jm_oolat_%s, 8) != 0 || jm_n == 0 ||\n", svname(a));
            fprintf(f, "\t\t\t    jm_n > JOIST_MIG_WINDOW_MAX / (sizeof (%s)))\n\t\t\t\tgoto bad;\n", elem(a));
            fprintf(f, "\t\t\tjm_ool_%s.n = jm_n * sizeof (%s);\n", svname(a), elem(a));
            fprintf(f, "\t\t} else if (jm_n > sizeof jm_b.w ||\n");
            fprintf(f, "\t\t    (jm_%s = (%s)(uintptr_t)joist_mig_ref(&jm_b, jm_n * sizeof (%s))) == 0)\n",
                    svname(a), st, elem(a));
            fprintf(f, "\t\t\tgoto bad;\n\t\tjm_%sCnt = (mach_msg_type_number_t)jm_n;\n\t}\n", svname(a));
        } else {
            fprintf(f, "\tuint64_t jm_space_%s[JOIST_MIG_BUF_WORDS];\n", svname(a));
            fprintf(f, "\t%s jm_%s = (%s)(uintptr_t)jm_space_%s;\n", st, svname(a), st, svname(a));
            fprintf(f, "\tmach_msg_type_number_t jm_%sCnt = sizeof jm_space_%s / (sizeof (%s));\n", svname(a),
                    svname(a), elem(a));
            if (win_out(rt, a)) {
                /* The slice of the caller's write window offered for it. */
                fprintf(f, "\tuint64_t jm_win_%s[2];\n", svname(a));
                fprintf(f, "\tif (joist_mig_get(&jm_b, jm_win_%s, 16) != 0 || jm_win_%s[0] > JOIST_MIG_WINDOW_MAX ||\n",
                        svname(a), svname(a));
                fprintf(f, "\t    jm_win_%s[1] > JOIST_MIG_WINDOW_MAX)\n\t\tgoto bad;\n", svname(a));
            }
        }
        break;
    case W_PORT:
        fprintf(f, "\tmach_port_t jm_%s = MACH_PORT_NULL;\n", svname(a));
        if (a->argPoly != argNULL && (akCheck(a->argPoly->argKind, akbServerArg) || !is_in(a))) {
            fprintf(f, "\tmach_msg_type_name_t jm_%sPoly = %s;\n", svname(a),
                    is_in(a) ? "MACH_MSG_TYPE_PORT_SEND" : "MACH_MSG_TYPE_COPY_SEND");
        }
        if (is_in(a)) {
            fprintf(f, "\tif (in->ncaps <= %d)\n\t\tgoto bad;\n\tjm_%s = in->cap[%d];\n", *k, svname(a), *k);
            *k += 1;
        }
        break;
    default:
        break;
    }
}

/* An argument MIG translates in (intran, intranpayload) and destroys after
 * the routine (its destructor, akbDestroy): its translation is kept in
 * jm_t_NAME, so the destructor gets what the routine got. */
static int has_dtor(const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    if (!akCheck(a->argKind, akbDestroy) || akCheck(a->argKind, akbIndefinite) ||
        it->itDestructor == strNULL) {
        return 0;
    }
    if (akIdent(a->argKind) == akeRequestPort) {
        return it->itInTransPayload != strNULL || it->itInTrans != strNULL;
    }
    return it->itInTrans != strNULL && is_in(a);
}

/* Its translation, as the routine would get it inline. */
static void server_trans(FILE *f, const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    if (akIdent(a->argKind) == akeRequestPort) {
        if (it->itInTransPayload != strNULL) {
            fprintf(f, "%s(in->badge)", it->itInTransPayload);
        } else {
            fprintf(f, "%s((mach_port_t)in->badge)", it->itInTrans);
        }
    } else {
        fprintf(f, "%s(jm_%s)", it->itInTrans, svname(a));
    }
}

/* The server routine's argument for a. */
static void server_arg(FILE *f, const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    const argument_t *p = a->argParent;
    if (has_dtor(a)) {
        fprintf(f, "%sjm_t_%s", a->argByReferenceServer ? "&" : "", svname(a));
        return;
    }
    switch (akIdent(a->argKind)) {
    case akeRequestPort:
        if (it->itInTransPayload != strNULL) {
            fprintf(f, "%s(in->badge)", it->itInTransPayload);
        } else if (it->itInTrans != strNULL) {
            fprintf(f, "%s((mach_port_t)in->badge)", it->itInTrans);
        } else {
            fprintf(f, "(mach_port_t)in->badge");
        }
        return;
    case akeReplyPort:
        fprintf(f, "MACH_PORT_NULL"); /* the call's reply capability: implicit */
        return;
    case akeMsgSeqno:
        fprintf(f, "0");
        return;
    case akeServerCopy:
        fprintf(f, "0"); /* the data is in the message: copy it to keep it */
        return;
    case akeCount:
    case akeCountInOut:
        fprintf(f, "%sjm_%sCnt", a->argByReferenceServer ? "&" : "", svname(p));
        return;
    case akePoly:
        if (akIdent(p->argKind) == akeReplyPort) {
            fprintf(f, "MACH_MSG_TYPE_MAKE_SEND_ONCE");
        } else {
            fprintf(f, "%sjm_%sPoly", a->argByReferenceServer ? "&" : "", svname(p));
        }
        return;
    case akeDealloc:
        if (a->argByReferenceServer) {
            fprintf(f, "&jm_%sDealloc", svname(p)); /* server_in's flag */
        } else {
            fprintf(f, "0");
        }
        return;
    default:
        break;
    }
    if (a->argByReferenceServer) {
        fprintf(f, "&");
    }
    if (it->itInTrans != strNULL && is_in(a)) {
        fprintf(f, "%s(jm_%s)", it->itInTrans, svname(a));
    } else {
        fprintf(f, "jm_%s", svname(a));
    }
}

/* Each out argument into the reply, the first failure kept in jm_fail
 * (then nothing more is put, but every dealloc result is still freed: the
 * dealloc review, docs/phase5-data/step9-dealloc/). */
static void server_out(FILE *f, const routine_t *rt, const argument_t *a)
{
    const ipc_type_t *it = a->argType;
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\tif (jm_fail == KERN_SUCCESS && joist_mig_put(&jm_o, &jm_%s, sizeof jm_%s) != 0)\n"
                   "\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n", svname(a), svname(a));
        break;
    case W_STRING:
        fprintf(f, "\tif (jm_fail == KERN_SUCCESS) {\n\t\tuint64_t jm_n = strnlen(jm_%s, sizeof jm_%s);\n", svname(a),
                svname(a));
        fprintf(f, "\t\tif (jm_n == sizeof jm_%s || (jm_n++, joist_mig_put(&jm_o, &jm_n, 8) != 0) ||\n", svname(a));
        fprintf(f, "\t\t    joist_mig_put(&jm_o, jm_%s, jm_n) != 0)\n", svname(a));
        fprintf(f, "\t\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n\t}\n");
        break;
    case W_VAR:
        fprintf(f, "\t{\n\t\tuint64_t jm_n = jm_%sCnt;\n", svname(a));
        if (win_out(rt, a)) {
            /* In line if it fits with room kept for what follows; else in
             * the slice of the caller's write window offered for it, if it
             * holds it (0032). */
            fprintf(f, "\t\tif (jm_fail != KERN_SUCCESS) {\n");
            fprintf(f, "\t\t} else if (8u + joist_mig_align(jm_n * sizeof (%s)) + ", elem(a));
            reserve_after(f, rt, a, 1);
            fprintf(f, " <= joist_mig_room(&jm_o)) {\n");
            fprintf(f, "\t\t\tif (joist_mig_put(&jm_o, &jm_n, 8) != 0 ||\n");
            fprintf(f, "\t\t\t    joist_mig_put(&jm_o, (const void *)(uintptr_t)jm_%s, jm_n * sizeof (%s)) != 0)\n",
                    svname(a), elem(a));
            fprintf(f, "\t\t\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n");
            fprintf(f, "\t\t} else if (jm_win_%s[0] != 0 && jm_n * sizeof (%s) <= jm_win_%s[0]) {\n", svname(a),
                    elem(a), svname(a));
            fprintf(f, "\t\t\tuint64_t jm_c[2] = {jm_n | JOIST_MIG_OOL, jm_win_%s[1]};\n", svname(a));
            fprintf(f, "\t\t\tif (joist_mig_write_all(jm_win_%s[1], (const void *)(uintptr_t)jm_%s, jm_n * sizeof (%s)) != 0)\n",
                    svname(a), svname(a), elem(a));
            fprintf(f, "\t\t\t\tjm_fail = JOIST_MIG_BAD_ARGUMENTS;\n");
            fprintf(f, "\t\t\telse if (joist_mig_put(&jm_o, jm_c, 16) != 0)\n\t\t\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n");
            fprintf(f, "\t\t} else\n\t\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n");
        } else {
            fprintf(f, "\t\tif (jm_fail == KERN_SUCCESS && (jm_n > sizeof jm_o.w / (sizeof (%s)) ||\n", elem(a));
            fprintf(f, "\t\t    joist_mig_put(&jm_o, &jm_n, 8) != 0 ||\n");
            fprintf(f, "\t\t    joist_mig_put(&jm_o, (const void *)(uintptr_t)jm_%s, jm_n * sizeof (%s)) != 0))\n",
                    svname(a), elem(a));
            fprintf(f, "\t\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n");
        }
        if (a->argDeallocate != d_NO) {
            /* The routine gave memory of its own: MIG would have moved it.
             * With `dealloc[]`, only if the routine said so (server_in). */
            if (a->argDeallocate == d_MAYBE && a->argDealloc != argNULL &&
                a->argDealloc->argByReferenceServer) {
                fprintf(f, "\t\tif (jm_%sDealloc && (void *)(uintptr_t)jm_%s != (void *)jm_space_%s)\n",
                        svname(a), svname(a), svname(a));
            } else {
                fprintf(f, "\t\tif ((void *)(uintptr_t)jm_%s != (void *)jm_space_%s)\n", svname(a), svname(a));
            }
            fprintf(f, "\t\t\tjoist_mig_deallocate((void *)(uintptr_t)jm_%s, jm_n * sizeof (%s));\n", svname(a),
                    elem(a));
        }
        fprintf(f, "\t}\n");
        break;
    case W_PORT:
        fprintf(f, "\tif (jm_fail == KERN_SUCCESS && joist_mig_right(out, (uint32_t)");
        if (it->itOutTrans != strNULL) {
            fprintf(f, "%s(jm_%s)", it->itOutTrans, svname(a));
        } else {
            fprintf(f, "jm_%s", svname(a));
        }
        if (a->argPoly != argNULL) {
            fprintf(f, ", (int)jm_%sPoly", svname(a));
        } else {
            fprintf(f, ", %d", (int)it->itInName);
        }
        fprintf(f, ") != 0)\n\t\tjm_fail = JOIST_MIG_ARRAY_TOO_LARGE;\n");
        break;
    default:
        break;
    }
}

static void write_server_routine(FILE *f, const routine_t *rt)
{
    fprintf(f, "\n/* Routine %s */\nstatic void _X%s(struct joist_mig_msg *in, struct joist_mig_msg *out)\n{\n",
            rt->rtName, rt->rtName);
    if (!carried(rt)) {
        fprintf(f, "\t(void)in;\n\tout->r[0] = (uint32_t)JOIST_MIG_BAD_ARGUMENTS;\n\tout->ncaps = 0;\n\tout->len = 0;\n}\n");
        return;
    }
    fprintf(f, "\tstruct joist_mig_body jm_b;\n\tstruct joist_mig_body jm_o;\n\tkern_return_t jm_r;\n");
    /* An in array from the caller's read window (0032): the stub's own
     * memory, freed when it returns; declared before any jump. */
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg) && is_in(a) && wire_of(a) == W_VAR) {
            fprintf(f, "\tstruct joist_mig_ool jm_ool_%s __attribute__((cleanup(joist_mig_ool_free))) = {0, 0};\n",
                    svname(a));
            fprintf(f, "\tuint64_t jm_oolat_%s = 0;\n", svname(a));
        }
    }
    fprintf(f, "\tif (joist_mig_recv(in, &jm_b) != 0)\n\t\tgoto bad;\n\tjm_o.at = jm_o.end = 0;\n");
    int k = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg)) {
            server_in(f, rt, a, &k);
        }
    }
    fprintf(f, "\tif (jm_b.at != jm_b.end)\n\t\tgoto bad; /* more than it takes */\n");
    /* The windowed in arrays, read once the request is known good: a
     * refusal or a short copy, and the routine isn't called. */
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg) && is_in(a) && wire_of(a) == W_VAR) {
            fprintf(f, "\tif (jm_ool_%s.n != 0) {\n", svname(a));
            fprintf(f, "\t\tif (joist_mig_ool_read(&jm_ool_%s, jm_oolat_%s) != 0)\n\t\t\tgoto bad;\n", svname(a),
                    svname(a));
            fprintf(f, "\t\tjm_%s = (%s)(uintptr_t)jm_ool_%s.p;\n\t}\n", svname(a), FetchServerType(a->argType),
                    svname(a));
        }
    }
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg) && has_dtor(a)) {
            fprintf(f, "\t%s jm_t_%s = ", a->argType->itTransType, svname(a));
            server_trans(f, a);
            fprintf(f, ";\n");
        }
    }
    fprintf(f, "\tjm_r = %s(", rt->rtServerName);
    int first = 1;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg)) {
            fprintf(f, first ? "" : ", ");
            server_arg(f, a);
            first = 0;
        }
    }
    fprintf(f, ");\n");
    /* MIG's destructors, after the routine whatever it returned, last
     * argument first (server.c's WriteDestroyArg). */
    const argument_t *dt[64];
    int ndt = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL && ndt < 64; a = a->argNext) {
        if (akCheck(a->argKind, akbServerArg) && has_dtor(a)) {
            dt[ndt++] = a;
        }
    }
    while (ndt-- > 0) {
        fprintf(f, "\t%s(jm_t_%s);\n", dt[ndt]->argType->itDestructor, svname(dt[ndt]));
    }
    fprintf(f, "\tout->r[0] = (uint32_t)jm_r;\n\tout->ncaps = 0;\n");
    fprintf(f, "\tif (jm_r != KERN_SUCCESS) {\n\t\tout->len = 0;\n\t\tout->r[1] = out->r[2] = out->r[3] = 0;\n\t\treturn;\n\t}\n");
    int outs = 0;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (is_out(a) && akCheck(a->argKind, akbServerArg)) {
            outs += wire_of(a) != W_NONE;
        }
    }
    if (outs != 0) {
        fprintf(f, "\tkern_return_t jm_fail = KERN_SUCCESS;\n");
    }
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (is_out(a) && akCheck(a->argKind, akbServerArg)) {
            server_out(f, rt, a);
        }
    }
    if (outs != 0) {
        fprintf(f, "\tif (jm_fail != KERN_SUCCESS) {\n\t\tout->r[0] = (uint32_t)jm_fail;\n\t\tout->ncaps = 0;\n"
                   "\t\tout->len = 0;\n\t\treturn;\n\t}\n");
    }
    fprintf(f, "\tjoist_mig_send(out, &jm_o);\n\treturn;\n");
    fprintf(f, "bad:\n\tout->r[0] = (uint32_t)JOIST_MIG_BAD_ARGUMENTS;\n\tout->ncaps = 0;\n\tout->len = 0;\n}\n");
}

static void write_imports(FILE *f, const statement_t *stats, statement_kind_t which)
{
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skImport || s->stKind == which) {
            WriteImport(f, s->stFileName);
        }
    }
}

static const char *base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s != NULL ? s + 1 : p;
}

static void write_user(FILE *f, const statement_t *stats)
{
    fprintf(f, "/* Generated by MIG's Joist mode (third_party/mig/joistmig.c) from %s. */\n",
            SubsystemName);
    fprintf(f, "#ifndef _GNU_SOURCE\n#define _GNU_SOURCE 1\n#endif\n");
    fprintf(f, "#include \"%s\"\n#include <joist_mig.h>\n#include <string.h>\n", base(UserHeaderFileName));
    write_imports(f, stats, skUImport);
    fprintf(f, "\n#ifndef mig_external\n#define mig_external\n#endif\n");
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine) {
            write_user_routine(f, s->stRoutine);
        }
    }
}

/* -i BASE (glibc's Machrules): each routine's user stub in a file of its
 * own, BASE<routine>.c, which includes no interface header (it may be
 * /dev/null), as migcom's individual files don't: Mach's standard headers
 * and the interface's imports give its types. */
static void write_user_individual(const char *prefix, const statement_t *stats)
{
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind != skRoutine) {
            continue;
        }
        char *name = strconcat(prefix, strconcat(s->stRoutine->rtName, ".c"));
        FILE *f = out_open(name);
        fprintf(f, "/* Generated by MIG's Joist mode (third_party/mig/joistmig.c) from %s. */\n",
                SubsystemName);
        fprintf(f, "#ifndef _GNU_SOURCE\n#define _GNU_SOURCE 1\n#endif\n");
        fprintf(f, "#include <mach/boolean.h>\n#include <mach/kern_return.h>\n"
                   "#include <mach/message.h>\n#include <mach/mach_types.h>\n"
                   "#include <mach/mig_errors.h>\n#include <stdint.h>\n"
                   "#include <joist_mig.h>\n#include <string.h>\n");
        write_imports(f, stats, skUImport);
        fprintf(f, "\n#ifndef mig_external\n#define mig_external\n#endif\n");
        write_user_routine(f, s->stRoutine);
        fclose(f);
        strfree(name);
    }
}

static void write_server(FILE *f, const statement_t *stats)
{
    fprintf(f, "/* Generated by MIG's Joist mode (third_party/mig/joistmig.c) from %s. */\n",
            SubsystemName);
    fprintf(f, "#ifndef _GNU_SOURCE\n#define _GNU_SOURCE 1\n#endif\n");
    fprintf(f, "#include \"%s\"\n#include <joist_mig.h>\n#include <string.h>\n", base(ServerHeaderFileName));
    write_imports(f, stats, skSImport);
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine) {
            write_server_routine(f, s->stRoutine);
        }
    }
    fprintf(f, "\n/* The demuxer: 1 if the routine is this interface's. */\n");
    fprintf(f, "int %s(struct joist_mig_msg *in, struct joist_mig_msg *out)\n{\n", ServerDemux);
    fprintf(f, "\tswitch (joist_mig_code(in)) {\n");
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine) {
            fprintf(f, "\tcase %u:\n\t\t_X%s(in, out);\n\t\treturn 1;\n", SubsystemBase + s->stRoutine->rtNumber,
                    s->stRoutine->rtName);
        }
    }
    fprintf(f, "\tdefault:\n\t\tout->r[0] = (uint32_t)JOIST_MIG_BAD_ID;\n");
    fprintf(f, "\t\tout->ncaps = 0;\n\t\tout->len = 0;\n\t\treturn 0;\n\t}\n}\n");
    /* MIG's other entry, which the Hurd's demuxers chain (libtrivfs's):
     * the routine for the message's id, or none. */
    fprintf(f, "\n/* The routine for the message's id, NULL if it isn't this interface's. */\n");
    fprintf(f, "joist_mig_routine_t %s_routine(const struct joist_mig_msg *in)\n{\n", ServerDemux);
    fprintf(f, "\tswitch (joist_mig_code(in)) {\n");
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine) {
            fprintf(f, "\tcase %u:\n\t\treturn _X%s;\n", SubsystemBase + s->stRoutine->rtNumber,
                    s->stRoutine->rtName);
        }
    }
    fprintf(f, "\tdefault:\n\t\treturn NULL;\n\t}\n}\n");
}

/* ---- the host's round-trip test (-test) ----
 *
 * A test server: each routine hashes what it received (the request port's
 * badge, then every in argument, in order) into jt_seen, and fills its out
 * arguments from the stream seeded with jt_out_seed. A test client: each
 * carried routine called with inputs from a seeded stream; it checks the
 * server saw the same hash and that every output is what the server
 * made. The fake transport (tools/mig-test) maps capability names on the
 * way (+1000 to the server, +2000 back), so a right that travelled in the
 * body instead would show. */

#define JT_STR 100u  /* a test string's characters, at most */
#define JT_BYTES 300 /* a test array's bytes, at most */

/* A struct passed by value (several fields: time_value_t, timespec_t):
 * after the call its padding bytes are unspecified in C, so the test hashes
 * it on neither side; it travels by the same byte copy as every other
 * argument, which those check. */
static int jt_by_value_struct(const argument_t *a, int client)
{
    const ipc_type_t *it = a->argType;
    return wire_of(a) == W_FIXED && it->itStruct && it->itNumber > 1 &&
           !(client ? a->argByReferenceUser : a->argByReferenceServer);
}

/* The hash of in argument a, as both sides take it; v is its value's
 * expression (an lvalue for FIXED). */
static void jt_mix_in(FILE *f, const argument_t *a, const char *v, const char *cnt, int client)
{
    if (jt_by_value_struct(a, client)) {
        fprintf(f, "\t/* %s: a struct passed by value, not hashed (its padding) */\n", a->argVarName);
        return;
    }
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\tjt_h = jt_mix(jt_h, &%s, sizeof %s);\n", v, v);
        break;
    case W_STRING:
        fprintf(f, "\tjt_h = jt_mix(jt_h, %s, strlen(%s) + 1);\n", v, v);
        break;
    case W_VAR:
        fprintf(f, "\t{\n\t\tuint64_t jt_n = %s;\n\t\tjt_h = jt_mix(jt_h, &jt_n, 8);\n", cnt);
        fprintf(f, "\t\tjt_h = jt_mix(jt_h, %s, jt_n * sizeof %s[0]);\n\t}\n", v, v);
        break;
    case W_PORT:
        /* (the transport renames a port +1000 on the way in; a null port
         * arrives null) */
        if (client) {
            fprintf(f, "\t{\n\t\tuint32_t jt_p = %s != 0 ? (uint32_t)%s + 1000u : 0u;\n", v, v);
        } else {
            fprintf(f, "\t{\n\t\tuint32_t jt_p = (uint32_t)%s;\n", v);
        }
        fprintf(f, "\t\tjt_h = jt_mix(jt_h, &jt_p, 4);\n\t}\n");
        break;
    default:
        break;
    }
}

/* The out array whose bound in argument b is, if any. */
static const argument_t *bound_target(const routine_t *rt, const argument_t *b)
{
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        const argument_t *by = argNULL;
        if (bound_of(rt, a, &by) != NULL && by == b) {
            return a;
        }
    }
    return argNULL;
}

/* An out value made from the stream: by the server into its arguments, or
 * by the client into jt_x_ (to compare). An array with a bound (0032) is
 * any size up to it, the server's own memory past its stub's buffer (cap);
 * bpre: the bound's argument's prefix ("" for the server, "jt_" for the
 * client). */
static void jt_make_out(FILE *f, const routine_t *rt, const argument_t *a, const char *v, const char *cnt,
                        const char *cap, const char *bpre)
{
    const ipc_type_t *it = a->argType;
    switch (wire_of(a)) {
    case W_FIXED:
        fprintf(f, "\tjt_fill(%s, sizeof *%s);\n", v, v);
        break;
    case W_STRING:
        fprintf(f, "\tjt_string(%s, sizeof (%s) < %u ? sizeof (%s) : %u);\n", v, FetchUserType(it), JT_STR + 1u,
                FetchUserType(it), JT_STR + 1u);
        break;
    case W_VAR: {
        const argument_t *by = argNULL;
        const struct bound *bd = rt != NULL ? bound_of(rt, a, &by) : NULL;
        if (bd != NULL) {
            fprintf(f, "\t{\n\t\tsize_t jt_b = (size_t)%s%s;\n", bpre, by->argVarName);
            fprintf(f, "\t\tsize_t jt_c = jt_b < JOIST_MIG_WINDOW_MAX / sizeof (*%s)[0] ? jt_b : JOIST_MIG_WINDOW_MAX / sizeof (*%s)[0];\n",
                    v, v);
            if (bd->zero_none) {
                /* 0: no bound, so the default, as an unbounded array */
                fprintf(f, "\t\tif (jt_b == 0)\n\t\t\tjt_c = JOIST_MIG_OUT_DEFAULT / sizeof (*%s)[0];\n", v);
            }
            fprintf(f, "\t\tsize_t jt_n = jt_size(jt_c * sizeof (*%s)[0]) / sizeof (*%s)[0];\n", v, v);
            fprintf(f, "\t\tint jt_o = %s;\n", a->argDeallocate != d_NO ? "jt_next() % 4u == 0" : "0");
            fprintf(f, "\t\tif (jt_o || jt_n > %s)\n\t\t\tjt_own(%s, jt_n * sizeof (*%s)[0]);\n", cap, v, v);
            fprintf(f, "\t\tjt_fill(*%s, jt_n * sizeof (*%s)[0]);\n\t\t%s = (mach_msg_type_number_t)jt_n;\n\t}\n", v, v,
                    cnt);
            break;
        }
        if (rt != NULL && out_array(a)) {
            /* No bound: any size up to the default (0032), the server's own
             * memory past its stub's buffer. */
            fprintf(f, "\t{\n\t\tsize_t jt_c = JOIST_MIG_OUT_DEFAULT / sizeof (*%s)[0];\n", v);
            fprintf(f, "\t\tsize_t jt_n = jt_size(jt_c * sizeof (*%s)[0]) / sizeof (*%s)[0];\n", v, v);
            fprintf(f, "\t\tint jt_o = %s;\n", a->argDeallocate != d_NO ? "jt_next() % 4u == 0" : "0");
            fprintf(f, "\t\tif (jt_o || jt_n > %s)\n\t\t\tjt_own(%s, jt_n * sizeof (*%s)[0]);\n", cap, v, v);
            fprintf(f, "\t\tjt_fill(*%s, jt_n * sizeof (*%s)[0]);\n\t\t%s = (mach_msg_type_number_t)jt_n;\n\t}\n", v, v,
                    cnt);
            break;
        }
        fprintf(f, "\t{\n\t\tsize_t jt_c = %d / sizeof (*%s)[0];\n", JT_BYTES, v);
        fprintf(f, "\t\tif (jt_c > %s)\n\t\t\tjt_c = %s;\n", cap, cap);
        fprintf(f, "\t\tsize_t jt_n = jt_next() %% (jt_c + 1u);\n");
        if (a->argDeallocate != d_NO) {
            fprintf(f, "\t\tif (jt_next() %% 4u == 0)\n\t\t\tjt_own(%s, jt_n * sizeof (*%s)[0]);\n", v, v);
        }
        fprintf(f, "\t\tjt_fill(*%s, jt_n * sizeof (*%s)[0]);\n\t\t%s = (mach_msg_type_number_t)jt_n;\n\t}\n", v, v,
                cnt);
        break;
    }
    case W_PORT:
        /* a quarter of them null (MACH_PORT_NULL: the runtime marks it) */
        fprintf(f, "\t{\n\t\tuint64_t jt_pr = jt_next();\n");
        fprintf(f, "\t\t*%s = jt_pr %% 4u == 0 ? 0 : (mach_port_t)(jt_pr %% 500u + 1u);\n\t}\n", v);
        break;
    default:
        break;
    }
}

static void write_test_server_routine(FILE *f, const routine_t *rt)
{
    char v[256];
    char c[256];
    fprintf(f, "\nkern_return_t %s\n(\n", rt->rtServerName);
    WriteList(f, rt->rtArgs, WriteServerVarDecl, akbServerArg, ",\n", "\n");
    fprintf(f, ")\n{\n\tuint64_t jt_h = JT_H0;\n");
    fprintf(f, "\t{\n\t\tuint32_t jt_p = (uint32_t)%s;\n\t\tjt_h = jt_mix(jt_h, &jt_p, 4);\n\t}\n",
            rt->rtRequestPort->argVarName);
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (!is_in(a) || !akCheck(a->argKind, akbServerArg)) {
            continue;
        }
        snprintf(v, sizeof v, a->argByReferenceServer ? "(*%s)" : "%s", a->argVarName);
        snprintf(c, sizeof c, "%s", a->argCount != argNULL ? a->argCount->argVarName : "0");
        jt_mix_in(f, a, v, c, 0);
    }
    fprintf(f, "\tjt_seen = jt_h;\n\tif (jt_out_seed %% 13u == 0)\n\t\treturn KERN_FAILURE; /* the error path */\n");
    fprintf(f, "\tjt_rng = jt_out_seed;\n");
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (!is_out(a) || !akCheck(a->argKind, akbServerArg) || wire_of(a) == W_NONE) {
            continue;
        }
        snprintf(v, sizeof v, "%s", a->argVarName);
        if (wire_of(a) == W_VAR) {
            snprintf(c, sizeof c, "*%s", a->argCount->argVarName);
            jt_make_out(f, rt, a, v, c, c, "");
        } else {
            jt_make_out(f, rt, a, v, "", "", "");
        }
        if (wire_of(a) == W_PORT && a->argPoly != argNULL && akCheck(a->argPoly->argKind, akbServerArg)) {
            fprintf(f, "\t*%s = MACH_MSG_TYPE_COPY_SEND;\n", a->argPoly->argVarName);
        }
        if (wire_of(a) == W_VAR && a->argDealloc != argNULL && a->argDealloc->argByReferenceServer) {
            /* A `dealloc[]` result: what it returns is to be freed (the
             * stub never frees its own buffer, whatever the flag says). */
            fprintf(f, "\t*%s = 1;\n", a->argDealloc->argVarName);
        }
    }
    fprintf(f, "\treturn KERN_SUCCESS;\n}\n");
}

/* A user argument's expression in the client's call. */
static void jt_call_arg(FILE *f, const argument_t *a)
{
    const argument_t *p = a->argParent;
    const char *amp = a->argByReferenceUser ? "&" : "";
    switch (akIdent(a->argKind)) {
    case akeRequestPort:
        fprintf(f, "jt_req");
        return;
    case akeCount:
    case akeCountInOut:
        fprintf(f, "%sjt_%sCnt", amp, p->argVarName);
        return;
    case akePoly:
        if (akIdent(p->argKind) == akeNormal) {
            fprintf(f, "%sjt_%sPoly", amp, p->argVarName);
        } else {
            fprintf(f, "%sjt_poly_unused", amp);
        }
        return;
    case akeNormal:
        fprintf(f, "%sjt_%s", amp, a->argVarName);
        return;
    default:
        fprintf(f, "%sjt_zero_%s", amp, a->argVarName);
        return;
    }
}

static void write_test_client_routine(FILE *f, const routine_t *rt)
{
    char v[256];
    char c[256];
    fprintf(f, "\nstatic int jt_call_%s(uint64_t jt_seed)\n{\n", rt->rtName);
    fprintf(f, "\tjt_rng = jt_seed;\n\tmach_port_t jt_req = (mach_port_t)(jt_next() %% 500u + 1u);\n");
    fprintf(f, "\tmach_msg_type_name_t jt_poly_unused = MACH_MSG_TYPE_COPY_SEND;\n\t(void)jt_poly_unused;\n");
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        const ipc_type_t *it = a->argType;
        if (!akCheck(a->argKind, akbUserArg)) {
            continue;
        }
        const char *n = a->argVarName;
        if (akIdent(a->argKind) != akeNormal) {
            if (akIdent(a->argKind) != akeRequestPort && akIdent(a->argKind) != akeCount &&
                akIdent(a->argKind) != akeCountInOut && akIdent(a->argKind) != akePoly) {
                fprintf(f, "\t%s jt_zero_%s;\n\tmemset(&jt_zero_%s, 0, sizeof jt_zero_%s);\n", FetchUserType(it), n,
                        n, n);
            }
            continue;
        }
        switch (wire_of(a)) {
        case W_FIXED:
            fprintf(f, "\t%s jt_%s;\n", FetchUserType(it), n);
            if (is_in(a) && bound_target(rt, a) != argNULL) {
                /* An out array's bound (0032): a size that crosses the
                 * in-line limit and the kernel's copy limit. */
                fprintf(f, "\tjt_%s = (%s)(jt_size(JT_BIG) / sizeof (%s));\n", n, FetchUserType(it),
                        elem(bound_target(rt, a)));
            } else if (is_in(a)) {
                fprintf(f, "\tjt_fill(&jt_%s, sizeof jt_%s);\n", n, n);
            }
            break;
        case W_STRING:
            fprintf(f, "\tchar jt_%s[sizeof (%s)];\n", n, FetchUserType(it));
            if (is_in(a)) {
                fprintf(f, "\tjt_string(jt_%s, %u);\n", n, JT_STR + 1u);
            }
            break;
        case W_VAR:
            if (is_in(a)) {
                /* Sizes that cross the in-line limit and the kernel's copy
                 * limit (0032): the read window. */
                fprintf(f, "\tstatic uint64_t jt_space_%s[JT_BIG / 8 + 1];\n", n);
            } else {
                fprintf(f, "\tuint64_t jt_space_%s[2];\n", n);
            }
            fprintf(f, "\t%s *jt_%s = (%s *)jt_space_%s;\n", FetchUserType(it->itElement), n,
                    FetchUserType(it->itElement), n);
            if (is_in(a)) {
                fprintf(f, "\tmach_msg_type_number_t jt_%sCnt = (mach_msg_type_number_t)(jt_size(JT_BIG) / sizeof jt_%s[0]);\n",
                        n, n);
                if (it->itNumber != 0 && !it->itIndefinite) {
                    fprintf(f, "\tif (jt_%sCnt > %uu)\n\t\tjt_%sCnt = %uu;\n", n, it->itNumber, n, it->itNumber);
                }
                fprintf(f, "\tjt_fill(jt_%s, jt_%sCnt * sizeof jt_%s[0]);\n", n, n, n);
                if (a->argPoly != argNULL && akCheck(a->argPoly->argKind, akbUserArg)) {
                    /* an array of names (names_arrays): the disposition says
                     * nothing, no right moves */
                    fprintf(f, "\tmach_msg_type_name_t jt_%sPoly = MACH_MSG_TYPE_COPY_SEND;\n", n);
                }
            } else {
                /* A small buffer: replies past it take the runtime's memory. */
                fprintf(f, "\tmach_msg_type_number_t jt_%sCnt = 16u / sizeof jt_%s[0];\n", n, n);
            }
            break;
        case W_PORT:
            /* a quarter of them null (MACH_PORT_NULL: the runtime marks it) */
            fprintf(f, "\tuint64_t jt_pr_%s = jt_next();\n", n);
            fprintf(f, "\tmach_port_t jt_%s = jt_pr_%s %% 4u == 0 ? 0 : (mach_port_t)(jt_pr_%s %% 500u + 1u);\n",
                    n, n, n);
            if (a->argPoly != argNULL && akCheck(a->argPoly->argKind, akbUserArg)) {
                fprintf(f, "\tmach_msg_type_name_t jt_%sPoly = MACH_MSG_TYPE_COPY_SEND;\n", n);
            }
            break;
        default:
            break;
        }
    }
    /* What the server must see. */
    fprintf(f, "\tuint64_t jt_h = JT_H0;\n\t{\n\t\tuint32_t jt_p = (uint32_t)jt_req;\n\t\tjt_h = jt_mix(jt_h, &jt_p, 4);\n\t}\n");
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (!is_in(a) || !akCheck(a->argKind, akbUserArg) || akIdent(a->argKind) != akeNormal) {
            continue;
        }
        snprintf(v, sizeof v, "jt_%s", a->argVarName);
        snprintf(c, sizeof c, "jt_%sCnt", a->argVarName);
        jt_mix_in(f, a, v, c, 1);
    }
    fprintf(f, "\tjt_out_seed = jt_next();\n\tjt_seen = 0;\n\tkern_return_t jt_r = %s(", rt->rtUserName);
    int first = 1;
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        if (akCheck(a->argKind, akbUserArg)) {
            fprintf(f, first ? "" : ", ");
            jt_call_arg(f, a);
            first = 0;
        }
    }
    fprintf(f, ");\n\tjt_check_windows(\"%s\");\n", rt->rtName);
    fprintf(f, "\tif (jt_out_seed %% 13u == 0) {\n\t\tif (jt_r != KERN_FAILURE || jt_seen != jt_h) {\n");
    fprintf(f, "\t\t\tjt_fail(\"%s\", jt_r, \"an error reply wasn't returned\");\n\t\t\treturn 0;\n\t\t}\n\t\treturn 1;\n\t}\n",
            rt->rtName);
    fprintf(f, "\tif (jt_r != KERN_SUCCESS || jt_seen != jt_h) {\n");
    fprintf(f, "\t\tjt_fail(\"%s\", jt_r, \"the server didn't see what was sent\");\n\t\treturn 0;\n\t}\n",
            rt->rtName);
    /* What it made, made again here. */
    fprintf(f, "\tjt_rng = jt_out_seed;\n");
    for (const argument_t *a = rt->rtArgs; a != argNULL; a = a->argNext) {
        const ipc_type_t *it = a->argType;
        if (!is_out(a) || !akCheck(a->argKind, akbUserArg) || akIdent(a->argKind) != akeNormal) {
            continue;
        }
        const char *n = a->argVarName;
        switch (wire_of(a)) {
        case W_FIXED:
            fprintf(f, "\t{\n\t\t%s jt_x_;\n\t", FetchUserType(it));
            jt_make_out(f, rt, a, "&jt_x_", "", "", "jt_");
            fprintf(f, "\t\tif (memcmp(&jt_x_, &jt_%s, sizeof jt_x_) != 0) {\n", n);
            fprintf(f, "\t\t\tjt_fail(\"%s\", 0, \"%s\");\n\t\t\treturn 0;\n\t\t}\n\t}\n", rt->rtName, n);
            break;
        case W_STRING:
            fprintf(f, "\t{\n\t\tchar jt_x_[sizeof (%s)];\n\t", FetchUserType(it));
            snprintf(v, sizeof v, "jt_x_");
            jt_make_out(f, rt, a, v, "", "", "");
            fprintf(f, "\t\tif (strcmp(jt_x_, jt_%s) != 0) {\n", n);
            fprintf(f, "\t\t\tjt_fail(\"%s\", 0, \"%s\");\n\t\t\treturn 0;\n\t\t}\n\t}\n", rt->rtName, n);
            break;
        case W_VAR:
            if (win_out(rt, a)) {
                fprintf(f, "\t{\n\t\tstatic uint64_t jt_xs_[JT_BIG / 8 + 1];\n");
            } else {
                fprintf(f, "\t{\n\t\tuint64_t jt_xs_[%d];\n", JT_BYTES / 8 + 1);
            }
            fprintf(f, "\t\t%s *jt_x_ = (%s *)jt_xs_;\n", FetchUserType(it->itElement), FetchUserType(it->itElement));
            fprintf(f, "\t\t%s **jt_xp_ = &jt_x_;\n\t\tmach_msg_type_number_t jt_xn_ = 0;\n\t\tsize_t jt_cap_ = (size_t)-1;\n",
                    FetchUserType(it->itElement));
            jt_make_out(f, rt, a, "jt_xp_", "jt_xn_", "jt_cap_", "jt_");
            fprintf(f, "\t\tif (jt_xn_ != jt_%sCnt || memcmp(jt_x_, jt_%s, jt_xn_ * sizeof jt_x_[0]) != 0) {\n", n, n);
            fprintf(f, "\t\t\tjt_fail(\"%s\", 0, \"%s\");\n\t\t\treturn 0;\n\t\t}\n", rt->rtName, n);
            fprintf(f, "\t\tif ((void *)jt_%s != (void *)jt_space_%s)\n\t\t\tjoist_mig_deallocate(jt_%s, jt_%sCnt * sizeof jt_%s[0]);\n",
                    n, n, n, n, n);
            fprintf(f, "\t\tif ((void *)jt_x_ != (void *)jt_xs_)\n\t\t\tjoist_mig_deallocate(jt_x_, jt_xn_ * sizeof jt_x_[0]);\n");
            fprintf(f, "\t}\n");
            break;
        case W_PORT:
            fprintf(f, "\t{\n\t\tmach_port_t jt_x_;\n\t");
            jt_make_out(f, rt, a, "&jt_x_", "", "", "jt_");
            fprintf(f, "\t\tif (jt_%s != (jt_x_ != 0 ? jt_x_ + 2000u : 0u)) {\n", n);
            fprintf(f, "\t\t\tjt_fail(\"%s\", 0, \"%s\");\n\t\t\treturn 0;\n\t\t}\n\t}\n", rt->rtName, n);
            break;
        default:
            break;
        }
    }
    fprintf(f, "\treturn 1;\n}\n");
}

static void write_test(FILE *f, const statement_t *stats)
{
    fprintf(f, "/* Generated by MIG's Joist mode (third_party/mig/joistmig.c) from %s: the\n", SubsystemName);
    fprintf(f, " * host's round-trip test server and client (-test). */\n");
    fprintf(f, "#ifndef _GNU_SOURCE\n#define _GNU_SOURCE 1\n#endif\n");
    fprintf(f, "#include \"%s\"\n#include \"%s\"\n#include <joist_mig.h>\n#include \"jt.h\"\n#include <string.h>\n",
            base(UserHeaderFileName), base(ServerHeaderFileName));
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine && carried(s->stRoutine)) {
            write_test_server_routine(f, s->stRoutine);
            write_test_client_routine(f, s->stRoutine);
        }
    }
    fprintf(f, "\n/* Every carried routine once, from seed; 0 if one failed. */\n");
    fprintf(f, "int jt_%s(uint64_t jt_seed, unsigned *jt_calls)\n{\n\tint jt_ok = 1;\n", SubsystemName);
    for (const statement_t *s = stats; s != stNULL; s = s->stNext) {
        if (s->stKind == skRoutine && carried(s->stRoutine)) {
            fprintf(f, "\tjt_ok &= jt_call_%s(jt_seed * 0x9e3779b97f4a7c15ull + %uu);\n\t(*jt_calls)++;\n",
                    s->stRoutine->rtName, s->stRoutine->rtNumber);
        }
    }
    fprintf(f, "\treturn jt_ok;\n}\n");
}

/* ---- the program ---- */

static void usage(void)
{
    fatal("usage: joistmig [-prefix P] [-subrprefix S] [-i BASE] -user U.c -header U.h -server S.c -sheader S.h");
}

int main(int argc, char **argv)
{
    set_program_name("joistmig");
    const char *individual = NULL;
    for (int i = 1; i < argc; i++) {
        const char *o = argv[i];
        /* migcom's flags without a value (mig's driver passes them on):
         * nothing here depends on them. */
        if (strcmp(o, "-q") == 0 || strcmp(o, "-Q") == 0 || strcmp(o, "-v") == 0 ||
            strcmp(o, "-V") == 0 || strcmp(o, "-s") == 0 || strcmp(o, "-S") == 0 ||
            strcmp(o, "-n") == 0 || strcmp(o, "-r") == 0 || strcmp(o, "-R") == 0) {
            continue;
        }
        if (i + 1 >= argc) {
            usage();
        }
        const char *v = argv[++i];
        if (strcmp(o, "-user") == 0) {
            UserFileName = strmake(v);
        } else if (strcmp(o, "-header") == 0) {
            UserHeaderFileName = strmake(v);
        } else if (strcmp(o, "-server") == 0) {
            ServerFileName = strmake(v);
        } else if (strcmp(o, "-sheader") == 0) {
            ServerHeaderFileName = strmake(v);
        } else if (strcmp(o, "-prefix") == 0) {
            RoutinePrefix = strmake(v);
        } else if (strcmp(o, "-subrprefix") == 0) {
            SubrPrefix = strmake(v);
        } else if (strcmp(o, "-test") == 0) {
            test_name = v;
        } else if (strcmp(o, "-i") == 0) {
            individual = v;
        } else if (strcmp(o, "-list") == 0 || strcmp(o, "-iheader") == 0) {
            /* A kernel server's files: not made here. */
        } else {
            usage();
        }
    }
    if ((UserFileName == strNULL && individual == NULL) || UserHeaderFileName == strNULL ||
        ServerFileName == strNULL) {
        usage();
    }
    init_global();
    LookNormal();
    (void)yyparse();
    if (errors > 0) {
        exit(1);
    }
    more_global();
    /* /dev/null names a file not wanted, whichever more_global left. */
    if (UserHeaderFileName != strNULL && strcmp(UserHeaderFileName, "/dev/null") == 0) {
        UserHeaderFileName = strNULL;
    }
    if (ServerHeaderFileName != strNULL && strcmp(ServerHeaderFileName, "/dev/null") == 0) {
        ServerHeaderFileName = strNULL;
    }
    if (UserFileName != strNULL && strcmp(UserFileName, "/dev/null") == 0) {
        UserFileName = strNULL;
    }
    if (ServerFileName != strNULL && strcmp(ServerFileName, "/dev/null") == 0) {
        ServerFileName = strNULL;
    }

    /* Each file asked for (a name MIG's more_global hasn't made NULL: it
     * does that to /dev/null). */
    FILE *f;
    if (UserHeaderFileName != strNULL) {
        f = out_open(UserHeaderFileName);
        WriteUserHeader(f, StatementList);
        fclose(f);
    }
    if (ServerHeaderFileName != strNULL) {
        JoistServerHeader = true;
        f = out_open(ServerHeaderFileName);
        WriteServerHeader(f, StatementList);
        fclose(f);
    }
    if (individual != NULL) {
        write_user_individual(individual, StatementList);
    } else if (UserFileName != strNULL) {
        if (UserHeaderFileName == strNULL) {
            fatal("-user needs -header: the stubs include it");
        }
        f = out_open(UserFileName);
        write_user(f, StatementList);
        fclose(f);
    }
    if (ServerFileName != strNULL) {
        if (ServerHeaderFileName == strNULL) {
            fatal("-server needs -sheader: the demuxer includes it");
        }
        f = out_open(ServerFileName);
        write_server(f, StatementList);
        fclose(f);
    }
    if (test_name != NULL) {
        f = out_open(test_name);
        write_test(f, StatementList);
        fclose(f);
    }
    return 0;
}
