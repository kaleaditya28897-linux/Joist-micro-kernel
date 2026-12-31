/* SPDX-License-Identifier: GPL-3.0-only */
/* glibcroot - starts the first glibc program on Joist (Phase 5 step 7, the
 * design's item 8; item 11 d's first run). Module 0 is mm, module 1 a
 * static program linked with glibc's sysdeps/joist (user/glibctest, built
 * by tools/phase5/glibc-test.sh).
 *
 * It plays the Hurd's exec server: the program's image loaded, its task
 * handed to mm (ADOPT, which puts mm's capability in the task's MM_SLOT),
 * the slots glibc's start-up fixes filled (the task's own capability in 1,
 * its first thread's in 2: glibc/sysdeps/joist/joist-thread.h), and its
 * stack laid out as glibc's _hurd_startup reads it (sysdeps/joist/
 * hurdstartup.c): argc, argv, a null pointer, envp, a null pointer, then a
 * struct hurd_startup_data, whose arrays (the descriptor table, the init
 * ports, the init ints) are in a page of their own. No init port is given:
 * with no proc server glibc starts no signal thread.
 *
 * Its descriptors 0, 1 and 2 are a console the root serves (the owner's
 * choice, 2026-11-07, for glibc's own tests: item 11 d): send rights in
 * slots 5, 6 and 7 to the root's endpoint, whose io_write
 * (console.defs, joistmig's server, built with glibc's headers by
 * tools/phase5/glibc-test.sh and linked in as GLIBC_CONSOLE) puts the
 * bytes out through the kernel's debug write; any other message is
 * answered MIG_BAD_ID. Its bootstrap port (slot 3) is the same endpoint
 * with another badge, where glibc's _exit, with no proc server, sends the
 * exit status (glibc/sysdeps/joist/joist-special.c, JOIST_BOOT_EXIT), and
 * from where it asks for its pid at start-up (JOIST_BOOT_PID).
 *
 * Module 2, if there is one, is the program's arguments and environment,
 * as text, a line a thing (put_args); without it, "glibctest joist" and
 * JOIST=phase5. Module 3, if there is one, is its stdin, which io_read
 * gives out from the start to its end (module 2 says how long it is),
 * then end of file, on any of the three descriptors: as much as a read
 * asks for, past the message through the caller's write window (0032).
 *
 * Then it serves the program until it ends itself (exit: task_terminate,
 * the task's own TASK_DESTROY), prints the exit status it was given, and
 * sees that mm forgot the task and has every page back.
 *
 * Built with GT_HELLO (Phase 5 step 10; the owner's design of 2026-11-16),
 * the program is the Hurd's trans/hello (tools/phase5/hello.sh), and the
 * root is the filesystem that attaches it and its first client: its
 * bootstrap port also answers fsys_startup (rootfs.defs: the control port
 * kept), then the root takes hello's root node with fsys_getroot and calls
 * it through joistmig's user stubs (io_read, io_seek, io_stat, io_write
 * refused), the stubs and the server built with glibc's headers into
 * GLIBC_HELLO. Last, hello is killed while a call of the root's waits in
 * it: the call fails, and the root's teardown checks finds nothing left.
 *
 * Built with GT_PAGER (Phase 6 step 8; docs/phase6-plan.md, step 7's
 * design, item 6), module 1 is libpager's test translator (user/pagertr,
 * tools/phase6/pagertr.sh), attached as hello is, and module 2 its client,
 * pagertest, a second glibc program: the root opens the translator's file
 * (fsys_getroot) read-write and read-only, starts the client with them as
 * its descriptors 3 and 4 and an exception handler's endpoint of its own
 * (pagertr.h's slots; the root makes it the task's fault handler), serves
 * both, kills the translator when the client asks (PTR_BOOT_KILL on its
 * bootstrap port), and checks the client's exit status and that mm forgot
 * both and has every page back.
 *
 * Built with GT_FS (Phase 7 step 4; docs/phase7-plan.md, choice 8 and step
 * 4's design, item 5; decision 0034), the program has a filesystem under
 * it: module 4 is stubfs (user/stubfs), a glibc program built by
 * tools/phase7/stubs.sh, and module 5 a ustar archive, stubfs's read-only
 * files, which the root maps into stubfs's task (GT_ARCHIVE_VA; its address
 * and length are stubfs's arguments). Modules 2 and 3 (the arguments, the
 * stdin) must then be there. The root starts stubfs before the program,
 * with the console and a bootstrap port of its own, on which it hands the
 * root its root directory's port (stubreg.defs, joistmig's server in
 * GLIBC_FS), which the program gets as its root and its working directory
 * (INIT_PORT_CRDIR, INIT_PORT_CWDIR). The program has no process port (the
 * design's item 1): it starts as every glibc program here has, its pid from
 * its bootstrap port. It is served as before; at its end stubfs is
 * destroyed, and mm must have forgotten both.
 *
 * With GT_FS_VICTIM too, a second client of stubfs (the design's item 7: "a
 * client killed mid-request doesn't stop stubfs serving another"): the
 * program's own image started once more as "glibctest filesvictim", with
 * the same root directory, which reads and writes stubfs's files in a loop
 * for ever; the root destroys its task when the program asks
 * (GT_BOOT_KILL on its bootstrap port): wherever it is then, or (a second
 * word of 1) only if it is found inside a request, its Call received by
 * the server and not yet answered (answer 2 if it isn't: the program asks
 * again), and says where it was.
 *
 * With GT_PROC too (step 5's, the design's item 1; no step 4 test builds
 * it), module 6 is procstub (user/procstub), started as stubfs is, which
 * hands the root the first process's port; the program gets it as
 * INIT_PORT_PROC, with which glibc starts its signal thread.
 *
 * With GT_SIGV too (Phase 7 step 5; with GT_PROC and GT_FS_VICTIM), the
 * second client is a process as well: procstub is started as "procstub 2",
 * hands over a second process's port (the first one's child, in its
 * session), and the second client, started as "glibctest sigvictim", gets
 * it as INIT_PORT_PROC. The program signals it (stopped, continued, ended
 * by a signal's default action); its end is no failure then. */
#define TEST_NAME "glibcroot"
#ifdef GT_PAGER
#define GT_HELLO 1
#include "../pagertr/pagertr.h"
#endif
#if defined(GT_FS) && defined(GT_HELLO)
#error "GT_FS is not built with GT_HELLO or GT_PAGER"
#endif
#if defined(GT_HELLO) || defined(GT_FS)
#define GT_CAPS 1 /* messages to and from the root carry capabilities */
#endif
#if defined(GT_FS) && !defined(LD_LOG)
/* Two or three glibc programs loaded (the program, stubfs, the second
 * client; glibc's tests have a 3 MiB stack): more pages than the loader's
 * log has by default. */
#define LD_LOG 4096u
#endif
#include "../lib/testroot.h"
/* mm's pool: at most one of the root's frames; the program's tree may have
 * half. A build for glibc's tests (tools/phase5/glibc-tests-run.sh) sets a
 * larger one, with larger frames, and more pages for mm's own tables. */
#ifndef GT_POOL_PAGES
#define GT_POOL_PAGES 512u
#endif
#define HOST_POOL_PAGES GT_POOL_PAGES
#ifdef GT_MM_TABLES
#define HOST_MM_TABLES GT_MM_TABLES
#endif
#include "../lib/mmhost.h"

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free);

/* The program's stack: STACK_TOP down, the start-up block in the page at
 * STACK_TOP (sp points at its first word), the arrays in a page below the
 * stack, a guard gap between. All below the image (CHILD_LO) and below
 * 4 GiB: glibc's anywhere window starts there (joist-vm.h). 128 KiB; a
 * build for glibc's tests (tools/phase5/glibc-tests-run.sh) sets 3 MiB,
 * the most there is room for below the image (some tests have megabytes
 * on the stack). */
#ifndef GT_STACK_PAGES
#define GT_STACK_PAGES 32u
#endif
_Static_assert(GT_STACK_PAGES >= 1u && GT_STACK_PAGES <= 768u, "the stack must fit below the image");
#define GT_BLOCK_VA    (CHILD_LO - 0x21000ull)                          /* 0x3df000 */
#define GT_STACK_LO    (GT_BLOCK_VA - GT_STACK_PAGES * (uint64_t)J_PAGE) /* 0x3bf000 */
#define GT_ARRAYS_VA   (GT_STACK_LO - 0x10000ull)                       /* 0x3af000 */
#define GT_DONATION    512u /* glibc's objects: a notification and two badges a thread, a
                             * context, 16 futex buckets, its name table's leaves */
#define GT_STUB_STACK_PAGES 32u /* a stub server's stack: the default's */
#ifndef GT_STUB_DONATION
#define GT_STUB_DONATION GT_DONATION /* a stub server's */
#endif
#define GT_PRIO        100u
#ifndef GT_WAIT_NS
#define GT_WAIT_NS     (60u * 1000u * J_MS)
#endif
/* The program's slots for its console and bootstrap port (below glibc's
 * fixed names: joist-ports.h), and the badges on the root's endpoint. */
#define GT_SLOT_BOOT   3u
#define GT_SLOT_FD0    5u
#define GT_FDS         3u
#define GT_BADGE_CON   1u
#define GT_BADGE_BOOT  2u
#define GT_BADGE_NODE  4u /* GT_HELLO: the node hello is attached to */
#define GT_BADGE_BOOT2 5u /* GT_PAGER: the client's bootstrap port */
#define GT_BADGE_FS    6u /* GT_FS: stubfs's bootstrap port */
#define GT_BADGE_PROC  7u /* GT_PROC: procstub's */
#define GT_BADGE_VICTIM 8u /* GT_FS_VICTIM: the second client's */
#define GT_BOOT_KILL   0x4a4f0011u /* the program's: the root destroys the second client */
#define GT_BOOT_EXIT   0x4a4f0001u /* joist-ports.h's JOIST_BOOT_EXIT */
#define GT_BOOT_PID    0x4a4f0002u /* and JOIST_BOOT_PID */
#define GT_BOOT_EXEC   0x4a4f0003u /* and JOIST_BOOT_EXEC: the program's execve, past its point of no return */
#define GT_BOOT_COUNTS 0x4a4f0012u /* the program's (glibctest's exec mode): mm's and the kernel's counts */
#define GT_ARGS_VA     (MOD_VA + 2u * 0x200000ull)
#define GT_ARGS_MAX    3000u      /* bytes of strings: they share the block's page */
#define GT_ARGS_WORDS  56u        /* argv and envp pointers, at most */

/* GT_FS: the modules, the program's slots for its root directory, its
 * working directory and its process port (fixed names, below 16), and
 * where stubfs has its archive (below glibc's anywhere window, above the
 * image and the break). */
#define GT_MOD_STUBFS   4u
#define GT_MOD_ARCHIVE  5u
#define GT_MOD_EXECSTUB 6u   /* if there: the program is started through it (Phase 7 step 7, item 8) */
#define GT_MOD_PROCSTUB 7u   /* GT_PROC */
#define GT_BADGE_EXEC  9u    /* execstub's bootstrap port */
#define GT_SLOT_EXEC   14u   /* stubfs's start-up name for execstub's port (user/stubfs/stubfs.c) */
/* The program's file in stubfs's archive, which execstub loads. Built
 * with GT_EXITPROG (Phase 7 step 9) it is the archive's /bin/exitprog
 * (user/exitprog, the exit program; module 2 has its arguments). */
#if defined(GT_EXITPROG) && !defined(GT_PROGRAM)
#define GT_PROGRAM "bin/exitprog"
#endif
#ifndef GT_PROGRAM
#define GT_PROGRAM "bin/program"
#endif
#define GT_MOD_VICTIM   100u /* not a module: module 1 again, as the second client */
#if defined(GT_PROC) && !defined(GT_FS)
#error "GT_PROC is built with GT_FS"
#endif
#define GT_SLOT_CRDIR   9u
#define GT_SLOT_CWDIR   10u
#define GT_SLOT_PROC    11u
/* GT_PROC: where procstub finds the program's task capability (GRANT
 * alone), and with GT_SIGV the second client's (user/procstub's
 * PROCSTUB_SLOT_TASK1 and 2). */
#define GT_PROCSTUB_TASK1 12u
#define GT_PROCSTUB_TASK2 13u
#define GT_ARCHIVE_VA   0x80000000ull
#define GT_STUBREG      47200u /* stubreg.defs' routine */
#define STUBREG_FS      1
#define STUBREG_PROC    2
#define STUBREG_PROC2   3 /* GT_SIGV: the second client's process port */
#define STUBREG_EXEC    4 /* execstub's port */

/* Hurd's numbers (hurd/hurd_types.h). */
#define INIT_PORT_CRDIR 0u
#define INIT_PORT_CWDIR 1u
#define INIT_PORT_PROC  3u
#define INIT_PORT_MAX 6u
#define INIT_INT_MAX  5u
#define INIT_UMASK    0u
#define INIT_PORT_BOOTSTRAP 5u

/* struct hurd_startup_data on x86-64 (hurd/hurdstartup.h): int flags;
 * mach_port_t *dtable; mach_msg_type_number_t dtablesize; mach_port_t
 * *portarray; ...size; int *intarray; ...size; vm_address_t stack_base;
 * vm_size_t stack_size; vm_address_t phdr; vm_size_t phdrsz; vm_address_t
 * user_entry: each in 8 bytes, 96 in all. */
enum { HSD_FLAGS, HSD_DTABLE, HSD_DTABLESIZE, HSD_PORTARRAY, HSD_PORTARRAYSIZE, HSD_INTARRAY,
       HSD_INTARRAYSIZE, HSD_STACK_BASE, HSD_STACK_SIZE, HSD_PHDR, HSD_PHDRSZ, HSD_USER_ENTRY,
       HSD_WORDS };

static uint8_t page[J_PAGE];

static void put64(uint64_t off, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        page[off + i] = (uint8_t)(v >> (8u * i));
    }
}

static void put32(uint64_t off, uint32_t v)
{
    for (unsigned i = 0; i < 4u; i++) {
        page[off + i] = (uint8_t)(v >> (8u * i));
    }
}

static uint64_t get(const uint8_t *p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = n; i > 0; i--) {
        v = v << 8 | p[i - 1u];
    }
    return v;
}

/* A string at `off` in the block; its address in the program. */
static uint64_t put_str(uint64_t *off, const char *s)
{
    uint64_t at = GT_BLOCK_VA + *off;
    while (*s != '\0') {
        page[(*off)++] = (uint8_t)*s++;
    }
    page[(*off)++] = 0;
    return at;
}

static void clear(void)
{
    for (unsigned i = 0; i < J_PAGE; i++) {
        page[i] = 0;
    }
}

/* Where the program's own image has its program headers (the module is
 * mapped here at MOD_VA + 2 MiB by ld_image): the PT_LOAD that holds
 * them, so glibc finds its PT_TLS (static TLS) and the rest. */
/* The module being laid out (GT_PAGER: 1, the translator, then 2, its
 * client), and its descriptors: GT_FDS, the console's, and GT_PAGER's
 * client two more, the file's (pagertr.h). */
static uint64_t lay_mod = 1;
static unsigned lay_nfds = GT_FDS;
static const uint32_t lay_fd_more[2] = {
#ifdef GT_PAGER
    PTR_SLOT_RW, PTR_SLOT_RO
#else
    0, 0
#endif
};

static void find_phdr(uint64_t *phdr, uint64_t *phdrsz)
{
    const uint8_t *img = (const uint8_t *)(uintptr_t)(MOD_VA + (lay_mod == GT_MOD_VICTIM ? 1u : lay_mod) * 0x200000ull);
    uint64_t phoff = get(img + 32, 8);
    uint64_t phnum = get(img + 56, 2);
    for (uint64_t i = 0; i < phnum; i++) {
        const uint8_t *ph = img + phoff + i * 56u;
        uint64_t off = get(ph + 8, 8), va = get(ph + 16, 8), filesz = get(ph + 32, 8);
        if (get(ph, 4) == 1u && off <= phoff && phoff + phnum * 56u <= off + filesz) {
            *phdr = va + (phoff - off);
            *phdrsz = phnum * 56u;
            return;
        }
    }
    die("the program's headers aren't in a loaded segment");
}

static uint64_t stdin_len; /* bytes of module 3, the program's stdin */
#ifdef GT_FS
static uint64_t archive_bytes; /* module 6's, mapped into stubfs; 0: none */
#endif

/* The program's argv and environment: module 2's text, put in the block
 * from `s` on; their addresses in v (argv, a null pointer, envp, a null
 * pointer); argc. A line a thing: "a ARG" an argument, "e NAME=VALUE" an
 * environment entry, "i BYTES" the length of the stdin in module 3. */
static uint64_t put_args(uint64_t nmods, uint64_t *s, uint64_t *v)
{
#ifdef GT_PAGER
    (void)nmods;
    if (lay_mod == 1) {
        v[0] = put_str(s, "pagertr");
        v[1] = 0;
        v[2] = 0;
        return 1;
    }
    v[0] = put_str(s, "pagertest");
#ifdef GT_PAGER_BENCH
    v[1] = put_str(s, "bench");
    v[2] = 0;
    v[3] = 0;
    return 2;
#else
    v[1] = 0;
    v[2] = 0;
    return 1;
#endif
#endif
#ifdef GT_FS
    if (lay_mod == GT_MOD_PROCSTUB) {
        v[0] = put_str(s, "procstub");
#ifdef GT_SIGV
        /* A second process, the first one's child: the second client's. */
        v[1] = put_str(s, "2");
        v[2] = 0;
        v[3] = 0;
        return 2;
#else
        v[1] = 0;
        v[2] = 0;
        return 1;
#endif
    }
    if (lay_mod == GT_MOD_EXECSTUB) {
        v[0] = put_str(s, "execstub");
        v[1] = 0;
        v[2] = 0;
        return 1;
    }
    if (lay_mod == GT_MOD_VICTIM) {
        v[0] = put_str(s, "glibctest");
#ifdef GT_SIGV
        v[1] = put_str(s, "sigvictim");
#else
        v[1] = put_str(s, "filesvictim");
#endif
        v[2] = 0;
        v[3] = 0;
        return 2;
    }
    if (lay_mod == GT_MOD_STUBFS) {
        v[0] = put_str(s, "stubfs");
        if (archive_bytes == 0) {
            v[1] = 0;
            v[2] = 0;
            return 1;
        }
        v[1] = put_str(s, "0x80000000"); /* GT_ARCHIVE_VA */
        char len[24];
        unsigned k = sizeof len;
        len[--k] = 0;
        for (uint64_t n = archive_bytes; n != 0; n /= 10u) {
            len[--k] = (char)('0' + n % 10u);
        }
        v[2] = put_str(s, len + k);
        v[3] = 0;
        v[4] = 0;
        return 3;
    }
#endif
    if (nmods < 3) {
#ifdef GT_HELLO
        v[0] = put_str(s, "hello"); /* no arguments: it takes none to start */
        v[1] = 0;
        v[2] = 0;
        return 1;
#else
        v[0] = put_str(s, "glibctest");
        v[1] = put_str(s, "joist");
        v[2] = 0;
        v[3] = put_str(s, "JOIST=phase5");
        v[4] = 0;
        return 2;
#endif
    }
    uint64_t pages = j_frame_pages(ld_mod_first + 2u);
    if (pages == 0 || pages > 1u) {
        die("module 2, the arguments, isn't one page");
    }
    must(j_map_run(ld_mod_first + 2u, 0, 1, J_ROOT_SELF, GT_ARGS_VA / J_PAGE, 0), "map (arguments)");
    const char *t = (const char *)(uintptr_t)GT_ARGS_VA;
    uint64_t env[GT_ARGS_WORDS];
    uint64_t argc = 0, envc = 0;
    for (uint64_t i = 0; i < J_PAGE && t[i] != '\0';) {
        char kind = t[i];
        uint64_t j = i + 2u; /* past the kind and its space */
        uint64_t e = i;
        while (e < J_PAGE && t[e] != '\0' && t[e] != '\n') {
            e++;
        }
        if (j > e || (kind != 'a' && kind != 'e' && kind != 'i')) {
            die("module 2: a line isn't 'a', 'e' or 'i' and a space");
        }
        if (kind == 'i') {
            stdin_len = 0;
            for (; j < e && t[j] >= '0' && t[j] <= '9'; j++) {
                stdin_len = stdin_len * 10u + (uint64_t)(t[j] - '0');
            }
        } else {
            if (argc + envc + 3u >= GT_ARGS_WORDS || *s + (e - j) + 1u > GT_ARGS_MAX + 512u) {
                die("module 2's arguments are too many or too long");
            }
            uint64_t at = GT_BLOCK_VA + *s;
            for (; j < e; j++) {
                page[(*s)++] = (uint8_t)t[j];
            }
            page[(*s)++] = 0;
            if (kind == 'a') {
                v[argc++] = at;
            } else {
                env[envc++] = at;
            }
        }
        i = e < J_PAGE && t[e] == '\n' ? e + 1u : e;
    }
    uint64_t n = argc;
    v[n++] = 0;
    for (uint64_t k = 0; k < envc; k++) {
        v[n++] = env[k];
    }
    v[n] = 0;
    return argc;
}

/* The task in `task` laid out to start; its stack pointer. */
static uint64_t lay_out(uint64_t task, uint64_t entry, uint64_t nmods)
{
    /* The arrays: init ports (all null but the bootstrap port), init ints,
     * the descriptor table
     * (the console, three times). */
    clear();
    uint64_t ports = GT_ARRAYS_VA, ints = GT_ARRAYS_VA + 64u, dtable = GT_ARRAYS_VA + 128u;
    put32(64u + 4u * INIT_UMASK, 022u);
    /* The bootstrap port: _hurd_init makes it the task's from here. */
    put32(4u * INIT_PORT_BOOTSTRAP, GT_SLOT_BOOT);
#ifdef GT_FS
    if (lay_mod == 1 || lay_mod == GT_MOD_VICTIM) {
        /* The program's (and the second client's): stubfs's root directory
         * twice. No process port (the design's item 1) but with GT_PROC. */
        put32(4u * INIT_PORT_CRDIR, GT_SLOT_CRDIR);
        put32(4u * INIT_PORT_CWDIR, GT_SLOT_CWDIR);
#ifdef GT_PROC
        if (lay_mod == 1) {
            put32(4u * INIT_PORT_PROC, GT_SLOT_PROC);
        }
#endif
#ifdef GT_SIGV
        /* Phase 7 step 5: the second client a process too (procstub's
         * second), so that the program can signal it. */
        if (lay_mod == GT_MOD_VICTIM) {
            put32(4u * INIT_PORT_PROC, GT_SLOT_PROC);
        }
#endif
    }
#endif
    for (unsigned i = 0; i < GT_FDS; i++) {
        put32(128u + 4u * i, GT_SLOT_FD0 + i);
    }
    for (unsigned i = GT_FDS; i < lay_nfds; i++) {
        put32(128u + 4u * i, lay_fd_more[i - GT_FDS]);
    }
    give_page(task, GT_ARRAYS_VA, J_MAP_W, page, 0, J_PAGE);

    /* The stack. A stub server's is the default's size whatever the
     * program's (glibc's tests are given 3 MiB: 768 frames, an object of
     * the kernel's each, which a stub has no use for). */
    unsigned stack_pages = GT_STACK_PAGES;
#ifdef GT_FS
    if (lay_mod != 1 && lay_mod != GT_MOD_VICTIM && stack_pages > GT_STUB_STACK_PAGES) {
        stack_pages = GT_STUB_STACK_PAGES;
    }
#endif
    uint64_t stack_lo = GT_BLOCK_VA - stack_pages * (uint64_t)J_PAGE;
    for (unsigned i = 0; i < stack_pages; i++) {
        give_page(task, stack_lo + (uint64_t)i * J_PAGE, J_MAP_W, page, 0, 0);
    }

    clear();
    uint64_t s = 512u; /* the strings, after the words */
    uint64_t av[GT_ARGS_WORDS];
    uint64_t argc = put_args(nmods, &s, av);
    uint64_t w = 0;
    put64(w, argc);
    unsigned nulls = 0;
    for (unsigned i = 0; nulls < 2u; i++) {
        put64(w += 8u, av[i]);
        nulls += av[i] == 0;
    }
    uint64_t d = w + 8u;
    uint64_t phdr = 0, phdrsz = 0;
    find_phdr(&phdr, &phdrsz);
    uint64_t v[HSD_WORDS] = {0};
    v[HSD_DTABLE] = dtable;
    v[HSD_DTABLESIZE] = lay_nfds;
    v[HSD_PORTARRAY] = ports;
    v[HSD_PORTARRAYSIZE] = INIT_PORT_MAX;
    v[HSD_INTARRAY] = ints;
    v[HSD_INTARRAYSIZE] = INIT_INT_MAX;
    v[HSD_STACK_BASE] = stack_lo;
    v[HSD_STACK_SIZE] = stack_pages * (uint64_t)J_PAGE;
    v[HSD_PHDR] = phdr;
    v[HSD_PHDRSZ] = phdrsz;
    v[HSD_USER_ENTRY] = entry;
    for (unsigned i = 0; i < HSD_WORDS; i++) {
        put64(d + 8u * i, v[i]);
    }
    give_page(task, GT_BLOCK_VA, J_MAP_W, page, 0, J_PAGE);
    return GT_BLOCK_VA;
}

/* ---- the console and the bootstrap port ---- */

/* MIG's runtime, as console.defs' server sees it (user/lib/joist_mig.h);
 * the server itself is GLIBC_CONSOLE's, weak: a root built without glibc
 * answers every message MIG_BAD_ID. */
#include "../lib/joist_mig.h"
int io_server(struct joist_mig_msg *in, struct joist_mig_msg *out) __attribute__((weak));
/* The routine it calls: Hurd's types (kern_return_t, io_t, data_t,
 * mach_msg_type_number_t, loff_t, vm_size_t) in their sizes. */
/* (new_offset: Phase 7 step 8, io.defs' replies as tools/phase5/hurd-patches
 * has them. The console's output has no file pointer: -1.) */
int io_write(uint32_t io, char *data, uint32_t n, int64_t offset, uint64_t *amount, int64_t *new_offset);

int io_write(uint32_t io, char *data, uint32_t n, int64_t offset, uint64_t *amount, int64_t *new_offset)
{
    (void)offset;
    if (io != GT_BADGE_CON) {
        return 1100; /* EOPNOTSUPP's Hurd value is unknown here: any error */
    }
    (void)j_debug_write(data, n);
    *amount = n;
    *new_offset = -1;
    return 0;
}

/* The stdin: module 3, mapped here; the next byte io_read gives. */
#define GT_STDIN_VA (MOD_VA + 3u * 0x200000ull)
static const uint8_t *stdin_bytes;
static uint64_t stdin_at;

int io_read(uint32_t io, char **data, uint32_t *n, int64_t offset, uint64_t amount, int64_t *new_offset);

int io_read(uint32_t io, char **data, uint32_t *n, int64_t offset, uint64_t amount, int64_t *new_offset)
{
    if (io != GT_BADGE_CON) {
        return 1100;
    }
    /* At OFFSET, or (-1) at the file pointer, which only then moves: the
     * Hurd's io_read (pread, Phase 5 step 10's measurement). */
    uint64_t at = offset >= 0 ? (uint64_t)offset : stdin_at;
    uint64_t k = stdin_bytes == 0 || at >= stdin_len ? 0 : stdin_len - at;
    k = k < amount ? k : amount;
    if (k > *n) {
        /* Past the room the server stub gives (its in-line buffer): the
         * module's own bytes, which the stub copies into the slice of the
         * caller's write window offered for them (decision 0032: a read
         * past the message), or refuses (MIG_ARRAY_TOO_LARGE) if it
         * offered none. The stub "frees" them after (dealloc):
         * joist_mig_deallocate is nothing here. */
        *data = (char *)(uintptr_t)(stdin_bytes + at);
    } else {
        memcpy(*data, stdin_bytes + at, (size_t)k);
    }
    if (offset < 0) {
        stdin_at += k;
    }
    *n = (uint32_t)k;
    *new_offset = (int64_t)stdin_at; /* the stdin's file pointer, as this read left it */
    return 0;
}

/* Module 3, if there is one: the stdin. */
static void map_stdin(uint64_t nmods)
{
    if (nmods < 4) {
        return;
    }
    uint64_t pages = j_frame_pages(ld_mod_first + 3u);
    if (pages == 0 || pages > J_MAP_SPAN || stdin_len > pages * J_PAGE) {
        die("module 3, the stdin, is empty, over 2 MiB, or shorter than module 2 says");
    }
    must(j_map_run(ld_mod_first + 3u, 0, pages, J_ROOT_SELF, GT_STDIN_VA / J_PAGE, 0), "map (stdin)");
    stdin_bytes = (const uint8_t *)(uintptr_t)GT_STDIN_VA;
}


static uint64_t root_ep_c;
static __attribute__((aligned(J_PAGE))) uint64_t ipc_buf[J_MSG_WORDS];
static uint64_t out_buf[J_MSG_WORDS];
static uint64_t next_pid = 2; /* the pids the root gives (1 would be init's) */
static int exited;
static int execd; /* the program called execve: it goes on in a task of mm's, which the root doesn't hold */
static uint64_t exit_status;
#ifdef GT_PAGER
/* The client's exit status, and the translator's task (killed at the
 * client's asking: 0 then). */
static int client_exited;
static uint64_t client_status;
static uint64_t translator_task;
static uint64_t translator_kill(void)
{
    if (translator_task == 0) {
        return 1;
    }
    uint64_t e = j_task_destroy(translator_task);
    translator_task = 0;
    j_puts("pagertr: the translator killed at the client's asking\n");
    return e;
}
#endif

#ifdef GT_CAPS
/* Where capabilities coming to the root land (a receive and a call's
 * reply alike): two slots, a fresh one once one is taken. */
static uint64_t land[2];
static void landing(void)
{
    for (unsigned i = 0; i < 2u; i++) {
        if (land[i] == 0) {
            land[i] = slot_new();
        }
    }
    must(j_recv_slots(land[0], land[1], 2), "recv_slots");
}
/* The capabilities a message brought, in its slots: no longer free. */
static void landed(uint64_t caps)
{
    for (unsigned i = 0; i < J_CAPS_COUNT(caps); i++) {
        uint64_t at = J_CAPS_SLOT(caps, i);
        for (unsigned k = 0; k < 2u; k++) {
            if (land[k] == at) {
                land[k] = 0;
            }
        }
    }
}
#endif
#ifdef GT_FS
/* stubreg.defs' server (joistmig's, GLIBC_FS) and its routine: a stub's
 * first port, kept (the slot it landed in). */
int stubreg_server(struct joist_mig_msg *in, struct joist_mig_msg *out) __attribute__((weak));
static uint64_t stub_port[5]; /* by STUBREG_* */
static int stub_exited[4];    /* stubfs, procstub, the second client, execstub: ended (never, in a good run) */
static uint64_t execstub_kill(int anywhere);
static uint64_t boot_counts(uint64_t which, struct j_msg *rep);
static uint64_t victim_kill(int mid_request);
static uint64_t stubfs_kill(void);
int stub_register(uint32_t boot, int kind, uint32_t port);
int stub_register(uint32_t boot, int kind, uint32_t port)
{
    if ((kind != STUBREG_FS && kind != STUBREG_PROC && kind != STUBREG_PROC2 && kind != STUBREG_EXEC) || port == 0 ||
        stub_port[kind] != 0 ||
        boot != (kind == STUBREG_FS ? GT_BADGE_FS : kind == STUBREG_EXEC ? GT_BADGE_EXEC : GT_BADGE_PROC)) {
        return 0x40000016; /* EINVAL */
    }
    stub_port[kind] = port;
    return 0;
}
#endif
#ifdef GT_HELLO
int fsys_server(struct joist_mig_msg *in, struct joist_mig_msg *out) __attribute__((weak));
#define HELLO_FSYS_STARTUP 22000u /* fsys.defs' first routine */
/* The node's servers (rootnode.defs, rootfile.defs: io and fs, prefixed). */
int node_io_server(struct joist_mig_msg *in, struct joist_mig_msg *out) __attribute__((weak));
int node_fs_server(struct joist_mig_msg *in, struct joist_mig_msg *out) __attribute__((weak));
static int node_server(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    return (node_io_server != 0 && node_io_server(in, out)) ||
           (node_fs_server != 0 && node_fs_server(in, out));
}
#endif

/* One message, if one comes within ns: answered. */
static void serve_one(uint64_t ns)
{
    struct j_msg m = {0};
#ifdef GT_CAPS
    landing();
#endif
    if (j_recv(root_ep_c, &m, ns) != J_OK) {
        return;
    }
#ifdef GT_CAPS
    landed(m.caps);
#endif
    struct j_msg rep = {0};
    if (m.badge == GT_BADGE_BOOT && (uint32_t)m.r[0] == GT_BOOT_PID) {
        /* The program's pid (no proc server yet): one word of body. */
        rep.r[0] = (uint64_t)8u << 32;
        rep.r[1] = next_pid++;
    } else if (m.badge == GT_BADGE_BOOT && (uint32_t)m.r[0] == GT_BOOT_EXIT) {
        exited = 1;
        exit_status = m.r[1];
#ifdef GT_PAGER
    } else if (m.badge == GT_BADGE_BOOT2 && (uint32_t)m.r[0] == GT_BOOT_PID) {
        rep.r[0] = (uint64_t)8u << 32;
        rep.r[1] = next_pid++;
    } else if (m.badge == GT_BADGE_BOOT2 && (uint32_t)m.r[0] == GT_BOOT_EXIT) {
        client_exited = 1;
        client_status = m.r[1];
    } else if (m.badge == GT_BADGE_BOOT2 && m.r[0] == PTR_BOOT_KILL) {
        rep.r[0] = translator_kill();
#endif
#ifdef GT_FS
    } else if (m.badge >= GT_BADGE_FS && m.badge <= GT_BADGE_EXEC && (uint32_t)m.r[0] == GT_BOOT_PID) {
        rep.r[0] = (uint64_t)8u << 32;
        rep.r[1] = next_pid++;
    } else if (m.badge >= GT_BADGE_FS && m.badge <= GT_BADGE_EXEC && (uint32_t)m.r[0] == GT_BOOT_EXIT) {
        stub_exited[m.badge - GT_BADGE_FS] = 1;
        j_puts(m.badge == GT_BADGE_FS ? "glibcroot: stubfs ended, exit status "
               : m.badge == GT_BADGE_PROC ? "glibcroot: procstub ended, exit status "
               : m.badge == GT_BADGE_EXEC ? "glibcroot: execstub ended, exit status "
                                          : "glibcroot: the second client ended, exit status ");
        j_putu(m.r[1]);
        j_puts("\n");
    } else if (m.badge == GT_BADGE_BOOT && (uint32_t)m.r[0] == GT_BOOT_EXEC) {
        execd = 1;
    } else if (m.badge == GT_BADGE_BOOT && (uint32_t)m.r[0] == GT_BOOT_COUNTS) {
        rep.r[0] = boot_counts(m.r[1], &rep);
    } else if (m.badge == GT_BADGE_BOOT && (uint32_t)m.r[0] == GT_BOOT_KILL) {
        /* The second client (its second word 0 or 1), or execstub (2: only
         * inside a request; 3: wherever it is), or stubfs (4). */
        rep.r[0] = m.r[1] == 4u                    ? stubfs_kill()
                   : m.r[1] == 2u || m.r[1] == 3u ? execstub_kill(m.r[1] == 3u)
                                                  : victim_kill(m.r[1] != 0);
#endif
    } else if ((m.badge == GT_BADGE_CON && io_server != 0)
#ifdef GT_FS
               || ((m.badge == GT_BADGE_FS || m.badge == GT_BADGE_PROC || m.badge == GT_BADGE_EXEC) &&
                   stubreg_server != 0 &&
                   (uint32_t)m.r[0] == GT_STUBREG)
#endif
#ifdef GT_HELLO
               || (m.badge == GT_BADGE_BOOT && fsys_server != 0 &&
                   (uint32_t)m.r[0] == HELLO_FSYS_STARTUP)
               || m.badge == GT_BADGE_NODE
#endif
    ) {
        struct joist_mig_msg in = {0};
        struct joist_mig_msg out = {0};
        for (unsigned i = 0; i < 4u; i++) {
            in.r[i] = m.r[i];
        }
        in.len = J_WORDS(m.caps);
        in.buf = ipc_buf;
        in.badge = m.badge;
        in.ncaps = J_CAPS_COUNT(m.caps);
        for (unsigned i = 0; i < in.ncaps; i++) {
            in.cap[i] = J_CAPS_SLOT(m.caps, i);
        }
        out.buf = out_buf;
        int (*server)(struct joist_mig_msg *, struct joist_mig_msg *) = io_server;
#ifdef GT_HELLO
        if (m.badge == GT_BADGE_BOOT) {
            server = fsys_server;
        } else if (m.badge == GT_BADGE_NODE) {
            server = node_server;
        }
#endif
#ifdef GT_FS
        if (m.badge == GT_BADGE_FS || m.badge == GT_BADGE_PROC || m.badge == GT_BADGE_EXEC) {
            server = stubreg_server;
        }
#endif
#ifdef GT_CAPS
        (void)joist_mig_nulls_in(&in); /* null ports back in their places */
#endif
        if (!server(&in, &out)) {
            out.r[0] = (uint32_t)JOIST_MIG_BAD_ID;
            out.len = 0;
            out.ncaps = 0;
        }
#ifdef GT_CAPS
        /* The answer's rights (fsys_startup's realnode, null: marked). */
        joist_mig_nulls_out(&out);
        uint32_t nout = out.ncaps <= 2u ? out.ncaps : 0;
        rep.caps = nout;
        for (uint32_t i = 0; i < nout; i++) {
            uint64_t mask = out.mask[i] != 0 ? out.mask[i] : J_R_SEND;
            rep.caps |= (uint64_t)out.cap[i] << (2u + 20u * i) | mask << (18u + 20u * i);
        }
#endif
        for (unsigned i = 0; i < 4u; i++) {
            rep.r[i] = out.r[i];
        }
        for (uint32_t i = 0; i < out.len && i < J_MSG_WORDS; i++) {
            ipc_buf[i] = out_buf[i];
        }
        rep.caps |= J_WORDS_SET(out.len);
    } else {
        rep.r[0] = (uint32_t)JOIST_MIG_BAD_ID;
    }
    (void)j_reply(&rep);
}

#if defined(GT_HELLO) || defined(GT_FS)
/* The client thread's own: its IPC buffer, and slots for capabilities its
 * calls' replies bring, taken from a pool the main thread made (the
 * loader's slot_new is the main thread's alone). */
static __attribute__((aligned(J_PAGE))) uint64_t cbuf[J_MSG_WORDS];
#define CLIENT_SLOTS 32u
static uint64_t cslot[CLIENT_SLOTS];
static unsigned cslot_next;
static uint64_t cland[2];
static void client_landing(void)
{
    for (unsigned i = 0; i < 2u; i++) {
        if (cland[i] == 0) {
            if (cslot_next == CLIENT_SLOTS) {
                die("hello: the client thread ran out of slots");
            }
            cland[i] = cslot[cslot_next++];
        }
    }
    must(j_recv_slots(cland[0], cland[1], 2), "recv_slots (client)");
}

/* A Call on the capability in slot `port`, for the user stubs (from the
 * client thread): the message's words through its IPC buffer, its
 * capabilities (rights as the stub asks, deleted after if it moves them),
 * the reply's landing in fresh slots. The kernel's refusals as Mach's
 * MACH_SEND_INVALID_DEST (the server gone) or MACH_SEND_INTERRUPTED (any
 * other), never 0. */
#ifdef GT_FS
#define HELLO_CALL_NS (120u * 1000u * J_MS) /* (the program's start through execstub: stubfs bounds it) */
#else
#define HELLO_CALL_NS (10u * 1000u * J_MS)
#endif
static int call_ns(uint32_t port, struct joist_mig_msg *m, uint64_t ns);
int joist_mig_call(uint32_t port, struct joist_mig_msg *m)
{
    return call_ns(port, m, HELLO_CALL_NS);
}
/* A routine's waittime (milliseconds): the Call's timeout, never more than
 * the root's own bound (and at least a nanosecond: 0 still sends). */
int joist_mig_call_timed(uint32_t port, struct joist_mig_msg *m, uint64_t ms)
{
    uint64_t ns = ms >= HELLO_CALL_NS / J_MS ? HELLO_CALL_NS : ms * J_MS;
    return call_ns(port, m, ns != 0 ? ns : 1u);
}
static int call_ns(uint32_t port, struct joist_mig_msg *m, uint64_t ns)
{
    struct j_msg c = {0};
    for (unsigned i = 0; i < 4u; i++) {
        c.r[i] = m->r[i];
    }
    joist_mig_nulls_out(m); /* null ports marked, not sent */
    for (unsigned i = 0; i < 4u; i++) {
        c.r[i] = m->r[i];
    }
    uint32_t len = m->len <= J_MSG_WORDS ? m->len : 0;
    for (uint32_t i = 0; i < len; i++) {
        cbuf[i] = m->buf[i];
    }
    uint32_t n = m->ncaps <= 2u ? m->ncaps : 0;
    c.caps = J_WORDS_SET(len) | n;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t mask = m->mask[i] != 0 ? m->mask[i] : J_R_SEND;
        c.caps |= (uint64_t)m->cap[i] << (2u + 20u * i) | mask << (18u + 20u * i);
    }
    client_landing();
    uint64_t e = j_call(port, &c, ns);
    if (e != J_OK && e != J_E_PEER && e != J_E_GONE) {
        j_puts("glibcroot: the kernel refused a client call: ");
        j_putu(e);
        j_puts("\n");
    }
    if (e != J_OK) {
        return e == J_E_PEER || e == J_E_GONE ? 0x10000003 : 0x10000007;
    }
    for (unsigned i = 0; i < J_CAPS_COUNT(c.caps); i++) {
        for (unsigned k = 0; k < 2u; k++) {
            if (cland[k] == J_CAPS_SLOT(c.caps, i)) {
                cland[k] = 0;
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        if (m->move[i]) {
            (void)j_cap_delete(m->cap[i]);
        }
    }
    for (unsigned i = 0; i < 4u; i++) {
        m->r[i] = c.r[i];
    }
    m->len = J_WORDS(c.caps);
    for (uint32_t i = 0; i < m->len && i < J_MSG_WORDS; i++) {
        m->buf[i] = cbuf[i];
    }
    m->ncaps = J_CAPS_COUNT(c.caps);
    for (uint32_t i = 0; i < m->ncaps; i++) {
        m->cap[i] = J_CAPS_SLOT(c.caps, i);
    }
    (void)joist_mig_nulls_in(m); /* the reply's null ports back */
    return 0;
}
#else
/* What the root's console needs of MIG's runtime: nothing calls them. */
int joist_mig_call(uint32_t port, struct joist_mig_msg *m)
{
    (void)port;
    (void)m;
    return 1;
}
int joist_mig_call_timed(uint32_t port, struct joist_mig_msg *m, uint64_t ms)
{
    (void)ms;
    return joist_mig_call(port, m);
}
#endif
/* An in array that came through the client's window (0032): the console's
 * io_write of more than a message carries in line (Phase 7 step 4: glibc's
 * fd-write.c sends up to the window's size in one io_write). One at a time
 * (the root serves one request at a time), up to one copy call's bytes;
 * past that the stub answers MIG_BAD_ARGUMENTS, and glibc's write goes on
 * in line. */
static char mig_in[65536];
static int mig_in_busy;
void *joist_mig_allocate(size_t bytes)
{
    if (bytes > sizeof mig_in || mig_in_busy) {
        return 0;
    }
    mig_in_busy = 1;
    return mig_in;
}
void joist_mig_deallocate(void *p, size_t bytes)
{
    (void)bytes;
    if (p == mig_in) {
        mig_in_busy = 0;
    }
}
/* Decision 0032's copies, through the reply serve_one holds while io_server
 * runs; the client's windows are not this root's (it makes no calls). */
int joist_mig_reply_read(uint64_t off, void *dst, size_t bytes, size_t *done)
{
    uint64_t n = 0;
    uint64_t e = j_reply_read(J_SLOT_NONE, off, dst, bytes, &n);
    *done = e == J_OK ? (size_t)n : 0;
    return e == J_OK ? 0 : -1;
}
int joist_mig_reply_write(uint64_t off, const void *src, size_t bytes, size_t *done)
{
    uint64_t n = 0;
    uint64_t e = j_reply_write(J_SLOT_NONE, off, src, bytes, &n);
    *done = e == J_OK ? (size_t)n : 0;
    return e == J_OK ? 0 : -1;
}
int joist_mig_window(unsigned kind, const void *va, size_t bytes)
{
    (void)kind;
    (void)va;
    (void)bytes;
    return -1;
}
void *joist_mig_window_allocate(size_t bytes)
{
    (void)bytes;
    return 0;
}
void joist_mig_window_free(void *p, size_t bytes)
{
    (void)p;
    (void)bytes;
}

#ifdef GT_HELLO
/* ---- the filesystem that attaches hello, and its first client ---- */

/* The Hurd's numbers (hurd/hurd_types.h, fcntl.h, errno.h on the Hurd). */
#define HURD_O_READ          1u
#define HURD_O_WRITE         2u
#define HURD_SEEK_SET        0
#define HURD_SEEK_CUR        1
#define HURD_SEEK_END        2
#define HURD_EBADF           0x40000009
#define MACH_COPY_SEND       19u /* MACH_MSG_TYPE_COPY_SEND */
#define HURD_FS_RETRY_NORMAL 1   /* retry_type: this is the file (retry_name empty) */
#define HELLO_TEXT           "Hello, world!\n"
#define HELLO_LEN            14u

/* hello's control port, from its fsys_startup (0: not yet). */
static uint64_t hello_control;
/* The node it is attached to: a send right to the root's endpoint, badged
 * GT_BADGE_NODE, given to it as fsys_startup's realnode and again whenever
 * it asks for another (io_duplicate, io_restrict_auth). */
static uint64_t node_cap;
#define NODE_SIZE 0 /* hello reports its own contents' size */

/* rootfs.defs' routine (joistmig's server, GLIBC_HELLO): the translator's
 * control port kept, no underlying node answered. */
int S_fsys_startup(uint32_t bootstrap, int openflags, uint32_t control_port, uint32_t *realnode,
                   uint32_t *realnodePoly);
int S_fsys_startup(uint32_t bootstrap, int openflags, uint32_t control_port, uint32_t *realnode,
                   uint32_t *realnodePoly)
{
    (void)bootstrap;
    (void)openflags;
    if (hello_control != 0 || control_port == 0) {
        return 0x40000011; /* EEXIST, or EINVAL: one translator here */
    }
    hello_control = control_port;
    *realnode = (uint32_t)node_cap;
    *realnodePoly = MACH_COPY_SEND;
    return 0;
}

/* The node's routines (rootnode.defs, rootfile.defs): what libtrivfs asks
 * of the node it is attached to. */
void hr_stat_fill(void *st, long long size);
int node_S_io_stat(uint32_t io, void *st);
int node_S_io_stat(uint32_t io, void *st)
{
    (void)io;
    hr_stat_fill(st, NODE_SIZE);
    return 0;
}
int node_S_io_restrict_auth(uint32_t io, uint32_t *new_object, uint32_t *poly, const uint32_t *uids,
                            uint32_t nuids, const uint32_t *gids, uint32_t ngids);
int node_S_io_restrict_auth(uint32_t io, uint32_t *new_object, uint32_t *poly, const uint32_t *uids,
                            uint32_t nuids, const uint32_t *gids, uint32_t ngids)
{
    (void)io;
    (void)uids;
    (void)nuids;
    (void)gids;
    (void)ngids;
    *new_object = (uint32_t)node_cap;
    *poly = MACH_COPY_SEND;
    return 0;
}
int node_S_io_duplicate(uint32_t io, uint32_t *newport, uint32_t *poly);
int node_S_io_duplicate(uint32_t io, uint32_t *newport, uint32_t *poly)
{
    (void)io;
    *newport = (uint32_t)node_cap;
    *poly = MACH_COPY_SEND;
    return 0;
}
int node_S_file_check_access(uint32_t file, int *allowed);
int node_S_file_check_access(uint32_t file, int *allowed)
{
    (void)file;
#ifdef GT_PAGER
    *allowed = (int)(HURD_O_READ | HURD_O_WRITE); /* the test translator's file is writable */
#else
    *allowed = (int)HURD_O_READ;
#endif
    return 0;
}

/* The user stubs (joistmig's, prefixed hr_, built with glibc's types:
 * ports are names, loff_t 64 bits, data_t a char pointer). */
int hr_fsys_getroot(uint32_t fsys, uint32_t dotdot, uint32_t dotdotPoly, const uint32_t *uids,
                    uint32_t nuids, const uint32_t *gids, uint32_t ngids, int flags, int *do_retry,
                    char *retry_name, uint32_t *file);
int hr_io_read(uint32_t io, char **data, uint32_t *n, int64_t offset, uint64_t amount, int64_t *new_offset);
int hr_io_seek(uint32_t io, int64_t offset, int whence, int64_t *newp);
int hr_io_write(uint32_t io, const char *data, uint32_t n, int64_t offset, uint64_t *amount, int64_t *new_offset);
int hr_io_stat(uint32_t io, void *st);
unsigned long hr_stat_bytes(void);
long long hr_stat_size(const void *st);
unsigned int hr_stat_mode(const void *st);

static uint64_t rdtsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

static char rbuf[4096];
static uint8_t statbuf[512];

/* io_read of `amount` at `offset` (-1: the file pointer): the bytes, as a
 * string's length, or -1 if refused. hello_noff: the file pointer the
 * reply reported (io.defs' new_offset, Phase 7 step 8). */
static int64_t hello_noff;
static int64_t hello_read(uint32_t file, int64_t offset, uint64_t amount, const char **got)
{
    char *data = rbuf;
    uint32_t n = sizeof rbuf;
    hello_noff = -2;
    if (hr_io_read(file, &data, &n, offset, amount, &hello_noff) != 0) {
        return -1;
    }
    *got = data;
    return n;
}

static int same(const char *a, const char *b, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

/* hello's first thread, for where it is when something fails. */
static uint64_t hello_thread;
static void hello_where(void)
{
    struct j_thread_regs regs;
    if (j_thread_read_regs(hello_thread, &regs) == J_OK) {
        j_puts("hello: its first thread at pc ");
        j_putu(regs.pc);
        j_puts(", sp ");
        j_putu(regs.sp);
        j_puts("\n");
    } else {
        j_puts("hello: its first thread is gone\n");
    }
}

/* The client's checks, on hello's root node. */
static uint32_t hello_client(void)
{
    uint32_t uids[1] = {0};
    uint32_t gids[1] = {0};
    int retry = -1;
    static char retry_name[1024];
    uint32_t file = 0;
    /* No parent directory (dotdot null): it is the root of nothing else. */
    int e = hr_fsys_getroot((uint32_t)hello_control, 0, MACH_COPY_SEND, uids, 1, gids, 1,
                            (int)HURD_O_READ, &retry, retry_name, &file);
    if (e != 0 || file == 0 || retry != HURD_FS_RETRY_NORMAL || retry_name[0] != 0) {
        j_puts("hello: fsys_getroot: result ");
        j_putu((uint64_t)(uint32_t)e);
        j_puts(", retry ");
        j_putu((uint64_t)(uint32_t)retry);
        j_puts(", file ");
        j_putu(file);
        j_puts("\n");
        hello_where();
    }
    check(e == 0 && file != 0 && retry == HURD_FS_RETRY_NORMAL && retry_name[0] == 0,
          "hello: fsys_getroot didn't give its root node");
    j_puts("hello: fsys_getroot ok\n");

    const char *got = 0;
    int64_t n = hello_read(file, 0, 100, &got);
    check(n == HELLO_LEN && same(got, HELLO_TEXT, HELLO_LEN), "hello: io_read of it whole");
    n = hello_read(file, 7, 5, &got);
    check(n == 5 && same(got, "world", 5), "hello: io_read at an offset");
    n = hello_read(file, HELLO_LEN, 10, &got);
    check(n == 0, "hello: io_read past the end isn't empty");
    j_puts("hello: io_read ok\n");

    /* The file pointer: io_read at -1 reads from it and moves it. */
    int64_t at = -1;
    check(hr_io_seek(file, 0, HURD_SEEK_SET, &at) == 0 && at == 0, "hello: io_seek SEEK_SET");
    n = hello_read(file, -1, 5, &got);
    check(n == 5 && same(got, "Hello", 5), "hello: io_read at the pointer");
    /* (Phase 7 step 8) The reply's new_offset is the file pointer, which
     * io_seek (SEEK_CUR, 0) tells. */
    int64_t noff1 = hello_noff;
    check(noff1 == 5 && hr_io_seek(file, 0, HURD_SEEK_CUR, &at) == 0 && at == noff1,
          "hello: io_read's reply doesn't report the file pointer");
    check(hr_io_seek(file, 2, HURD_SEEK_CUR, &at) == 0 && at == 7, "hello: io_seek SEEK_CUR");
    n = hello_read(file, -1, 100, &got);
    check(n == 7 && same(got, "world!\n", 7), "hello: io_read the rest");
    int64_t noff2 = hello_noff;
    check(noff2 == HELLO_LEN && hr_io_seek(file, 0, HURD_SEEK_CUR, &at) == 0 && at == noff2,
          "hello: io_read's reply doesn't report the file pointer at the end");
    check(hr_io_seek(file, -1, HURD_SEEK_END, &at) == 0 && at == HELLO_LEN - 1u, "hello: io_seek SEEK_END");
    j_puts("hello: io_seek ok\n");
    j_puts("hello: io_read's reply reports the file pointer (");
    j_putu((uint64_t)noff1);
    j_puts(" and ");
    j_putu((uint64_t)noff2);
    j_puts(", as io_seek) ok\n");

    check(hr_stat_bytes() <= sizeof statbuf, "hello: struct stat larger than the root's buffer");
    check(hr_io_stat(file, statbuf) == 0 && hr_stat_size(statbuf) == HELLO_LEN &&
              (hr_stat_mode(statbuf) & 0170000u) != 0,
          "hello: io_stat");
    j_puts("hello: io_stat ok\n");

    uint64_t wrote = 77;
    int64_t wnoff = 78;
    check(hr_io_write(file, "x", 1, 0, &wrote, &wnoff) == HURD_EBADF && wrote == 77 && wnoff == 78,
          "hello: io_write not refused");
    j_puts("hello: io_write refused ok\n");

    /* The plan's measurement, a MIG round trip against the raw IPC one
     * (ipcbench): io_seek(SEEK_CUR, 0), which changes nothing, 2 000 times
     * after 200 to warm, each timed with the TSC: joistmig's user stub, the
     * Call, libports' loop, libtrivfs's demuxer and hello's routine, and
     * back. The median, the least and the greatest, in TSC counts. */
    static uint64_t rt[2000];
    for (unsigned i = 0; i < 2200u; i++) {
        uint64_t t0 = rdtsc_now();
        int r = hr_io_seek(file, 0, HURD_SEEK_CUR, &at);
        uint64_t d = rdtsc_now() - t0;
        check(r == 0, "hello: io_seek in the measurement");
        if (i >= 200u) {
            rt[i - 200u] = d;
        }
    }
    for (unsigned i = 1; i < 2000u; i++) { /* insertion sort: 2 000 values */
        uint64_t x = rt[i];
        unsigned k = i;
        for (; k > 0 && rt[k - 1u] > x; k--) {
            rt[k] = rt[k - 1u];
        }
        rt[k] = x;
    }
    j_puts("hello: a MIG round trip (io_seek): median ");
    j_putu(rt[1000]);
    j_puts(", least ");
    j_putu(rt[0]);
    j_puts(", most ");
    j_putu(rt[1999]);
    j_puts(" TSC counts\n");
    return file;
}

/* ---- the client thread, and hello killed while its call waits ---- */

/* Where the client thread is: 0 running its checks, 1 done with them (the
 * main thread then stops hello's serving thread), 2 told to make its last
 * call (into hello's queue), 3 that call ended (its result in last_e). */
static volatile int phase;
static volatile int64_t last_n;
static __attribute__((aligned(16))) uint8_t client_stack[65536];

static void client_thread(void)
{
    must(j_ipc_buffer(cbuf), "ipc_buffer (client)");
    uint32_t file = hello_client();
    phase = 1;
    while (phase != 2) {
        sleep_ns(J_MS);
    }
    const char *got = 0;
    last_n = hello_read(file, 0, 100, &got);
    phase = 3;
    for (;;) {
        sleep_ns(1000u * J_MS);
    }
}

/* The main thread: hello's messages served while the client checks it;
 * then its serving thread stopped, the client's last call made into its
 * queue, and its task destroyed under it: that call must fail. */
static __attribute__((unused)) void hello_run(uint64_t task, uint64_t thread) /* (not GT_PAGER's) */
{
    for (unsigned i = 0; i < CLIENT_SLOTS; i++) {
        cslot[i] = slot_new();
    }
    uint64_t ct = slot_new();
    uint64_t csc = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, ct, (uint64_t)(uintptr_t)client_thread,
                        (uint64_t)(uintptr_t)(client_stack + sizeof client_stack - 8u)),
         "thread_spawn (client)");
    must(j_sc_create(csc, GT_PRIO, 10 * J_MS, 10 * J_MS), "sc_create (client)");
    must(j_sc_bind(csc, ct), "sc_bind (client)");
    uint64_t t0, now, ncpu;
    must(j_clock(&t0, &ncpu), "clock");
    while (phase != 1) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_WAIT_NS) {
            hello_where();
            die("hello: the client's checks didn't end");
        }
        serve_one(J_MS);
    }
    /* hello's one serving thread stopped (in its receive: a suspend ends
     * no wait, 0010 amended 2026-12-03): the call is delivered to it, and
     * waits for a reply that never comes; the task's end ends it. */
    must(j_thread_suspend(thread), "thread_suspend (hello)");
    phase = 2;
    sleep_ns(50u * J_MS);
    must(j_task_destroy(task), "task_destroy (hello)");
    must(j_clock(&t0, &ncpu), "clock");
    while (phase != 3) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_WAIT_NS) {
            die("hello: the client's last call never ended");
        }
        sleep_ns(J_MS);
    }
    check(last_n == -1, "hello: a call to a killed translator didn't fail");
    j_puts("hello: killed mid-request ok\n");
    must(j_thread_kill(ct), "thread_kill (client)");
    must(j_cap_delete(ct), "cap_delete (client)");
    must(j_cap_delete(csc), "cap_delete (client's context)");
}

#ifdef GT_PAGER
/* ---- GT_PAGER: libpager's test translator and its client ---- */

/* The translator's file, opened read-write and read-only by the root's
 * client thread (fsys_getroot: the translator asks the root's node
 * meanwhile, so the main thread serves). */
static volatile uint32_t pr_file[2];
static void pager_open_thread(void)
{
    must(j_ipc_buffer(cbuf), "ipc_buffer (client)");
    static const int flags[2] = {(int)(HURD_O_READ | HURD_O_WRITE), (int)HURD_O_READ};
    for (unsigned i = 0; i < 2u; i++) {
        uint32_t uids[1] = {0};
        uint32_t gids[1] = {0};
        int retry = -1;
        static char retry_name[1024];
        uint32_t file = 0;
        int e = hr_fsys_getroot((uint32_t)hello_control, 0, MACH_COPY_SEND, uids, 1, gids, 1, flags[i], &retry,
                                retry_name, &file);
        if (e != 0 || file == 0 || retry != HURD_FS_RETRY_NORMAL || retry_name[0] != 0) {
            j_puts("pagertr: fsys_getroot: result ");
            j_putu((uint64_t)(uint32_t)e);
            j_puts("\n");
            file = 0;
        }
        pr_file[i] = file;
    }
    phase = 1;
    for (;;) {
        sleep_ns(1000u * J_MS);
    }
}

#ifndef GT_PAGER_WAIT_NS
#define GT_PAGER_WAIT_NS (300u * 1000u * J_MS)
#endif

static void pager_run(struct worker *k, const struct j_counters *base)
{
    translator_task = k->task;
    for (unsigned i = 0; i < CLIENT_SLOTS; i++) {
        cslot[i] = slot_new();
    }
    uint64_t ct = slot_new();
    uint64_t csc = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, ct, (uint64_t)(uintptr_t)pager_open_thread,
                        (uint64_t)(uintptr_t)(client_stack + sizeof client_stack - 8u)),
         "thread_spawn (opener)");
    must(j_sc_create(csc, GT_PRIO, 10 * J_MS, 10 * J_MS), "sc_create (opener)");
    must(j_sc_bind(csc, ct), "sc_bind (opener)");
    uint64_t t0, now, ncpu;
    must(j_clock(&t0, &ncpu), "clock");
    while (phase != 1) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_WAIT_NS) {
            hello_where();
            die("pagertr: the root's opens didn't end");
        }
        serve_one(J_MS);
    }
    check(pr_file[0] != 0 && pr_file[1] != 0, "pagertr: the file wasn't opened read-write and read-only");
    j_puts("pagertr: fsys_getroot read-write and read-only ok\n");

    /* The client: module 2, a glibc program as the translator is, with the
     * file as its descriptors 3 and 4 and an exception handler's endpoint
     * of its own. */
    struct worker c;
    c.task = slot_new();
    c.thread = slot_new();
    c.sc = slot_new();
    uint64_t entry = ld_load_quota(2, c.task, GT_DONATION);
    lay_mod = 2;
    lay_nfds = GT_FDS + 2u;
    uint64_t sp = lay_out(c.task, entry, 3);
    uint64_t tmp = slot_new();
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, GT_BADGE_CON), "cap_mint (console)");
    for (unsigned i = 0; i < GT_FDS; i++) {
        must(j_cap_give(c.task, tmp, GT_SLOT_FD0 + i, J_R_SEND | J_R_GRANT), "cap_give (console)");
    }
    must(j_cap_delete(tmp), "cap_delete (console)");
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, GT_BADGE_BOOT2), "cap_mint (bootstrap)");
    must(j_cap_give(c.task, tmp, GT_SLOT_BOOT, J_R_SEND), "cap_give (bootstrap)");
    must(j_cap_delete(tmp), "cap_delete (bootstrap)");
    must(j_cap_give(c.task, pr_file[0], PTR_SLOT_RW, J_R_SEND), "cap_give (the file, read-write)");
    must(j_cap_give(c.task, pr_file[1], PTR_SLOT_RO, J_R_SEND), "cap_give (the file, read-only)");
    uint64_t exc = slot_new();
    must(j_obj_create(J_ENDPOINT, exc), "obj_create (the client's exception handler)");
    must(j_cap_give(c.task, exc, PTR_SLOT_EXC, J_R_ALL), "cap_give (exception endpoint)");
    must(j_cap_give(c.task, exc, PTR_SLOT_EXCS, J_R_SEND), "cap_give (exception endpoint, send)");
    must(j_task_set_fault(c.task, PTR_SLOT_EXCS), "task_set_fault (the client)");
    must(j_cap_give(mm_task, c.task, MM_S_ROOT + 1u, J_R_ALL), "cap_give (the client, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, MM_S_ROOT + 1u);
    check(r.r[0] == MM_OK, "mm's ADOPT of the client failed");
    must(j_cap_mint(mm_ep, tmp, J_R_SEND | J_R_GRANT, r.r[1]), "cap_mint (a task's capability to mm)");
    must(j_cap_give(c.task, tmp, PTR_SLOT_MMTASK, J_R_SEND | J_R_GRANT), "cap_give (a task's capability to mm)");
    must(j_cap_delete(tmp), "cap_delete (a task's capability to mm)");
    must(j_thread_spawn(c.task, c.thread, entry, sp), "thread_spawn (the client)");
    must(j_cap_give(c.task, c.task, 1, J_R_ALL), "cap_give (the client's own)");
    must(j_cap_give(c.task, c.thread, 2, J_R_ALL), "cap_give (its thread's)");
    j_puts("pagertr: the client started\n");
    worker_run(&c, GT_PRIO, 10 * J_MS, 10 * J_MS);

    /* Both served until the client exits. */
    must(j_clock(&t0, &ncpu), "clock");
    struct j_thread_regs regs;
    while (!client_exited) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_PAGER_WAIT_NS) {
            if (j_thread_read_regs(c.thread, &regs) == J_OK) {
                j_puts("pagertr: TIMEOUT, the client's first thread at pc ");
                j_putu(regs.pc);
                j_puts("\n");
            } else {
                j_puts("pagertr: TIMEOUT, the client's first thread gone\n");
            }
            j_exit(1);
        }
        serve_one(10u * J_MS);
    }
    for (unsigned i = 0; i < 100u && j_thread_read_regs(c.thread, &regs) == J_OK; i++) {
        serve_one(10u * J_MS);
    }
    j_puts("pagertr: the client's exit status ");
    j_putu(client_status);
    j_puts(", code ");
    j_putu((client_status >> 8) & 0xffu);
    j_puts("\n");
    check(client_status == 0, "pagertr: the client's checks failed");

    /* The teardown: the translator (if the client didn't have it killed),
     * the client, the root's own threads and capabilities. */
    if (translator_task != 0) {
        (void)j_task_destroy(k->task);
    }
    (void)j_task_destroy(c.task);
    must(j_thread_kill(ct), "thread_kill (opener)");
    (void)j_cap_delete(ct);
    (void)j_cap_delete(csc);
    (void)j_cap_delete(c.thread);
    (void)j_cap_delete(c.sc);
    (void)j_cap_delete(c.task);
    (void)j_cap_delete(k->thread);
    (void)j_cap_delete(k->sc);
    (void)j_cap_delete(k->task);
    (void)j_cap_delete(exc);
    (void)j_cap_delete(pr_file[0]);
    (void)j_cap_delete(pr_file[1]);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
    /* (A little after: the translator's death reaches mm by its watcher.) */
    expect_mm_soon(0, HOST_POOL_PAGES, "mm didn't forget the translator and its client, or lost pages", 200u,
                   5u * J_MS);
    struct j_counters cn;
    must(j_debug_counters(&cn), "debug_counters");
    check(cn.spaces == base->spaces && cn.threads == base->threads, "pagertr: a space or a thread was left");
    j_puts("glibcroot: all ok\n");
    j_exit(0);
}
#endif
#endif

#ifdef GT_FS
/* ---- stubfs under the program (Phase 7 step 4) ---- */

static struct worker stub[4]; /* stubfs, procstub (GT_PROC), the second client (GT_FS_VICTIM), execstub */
static struct j_counters run_base; /* the count without the program's threads */
static int victim_live;

/* A stub started: module `mod`, a glibc program as the first is, with the
 * console, a bootstrap port badged `badge`, and mm (its task in mm's slot
 * MM_S_ROOT + 1 + n). The second client (GT_MOD_VICTIM) is module 1's
 * image again. */
static void stub_start(unsigned n, uint64_t mod, uint64_t badge, uint64_t nmods)
{
    struct worker *k = &stub[n];
    k->task = slot_new();
    k->thread = slot_new();
    k->sc = slot_new();
    uint64_t entry = ld_load_quota(mod == GT_MOD_VICTIM ? 1u : mod, k->task, GT_STUB_DONATION);
    if (mod == GT_MOD_STUBFS) {
        /* Its archive, read-only, before it runs: as its image, a mapping
         * neither its libc's table nor mm knows. */
        uint64_t pages = j_frame_pages(ld_mod_first + GT_MOD_ARCHIVE);
        if (pages == 0) {
            die("module 5, the archive, isn't a frame");
        }
        for (uint64_t at = 0; at < pages; at += J_MAP_SPAN) {
            uint64_t run = pages - at < J_MAP_SPAN ? pages - at : J_MAP_SPAN;
            must(j_map_run(ld_mod_first + GT_MOD_ARCHIVE, at, run, k->task, GT_ARCHIVE_VA / J_PAGE + at, 0),
                 "map (the archive, into stubfs)");
        }
        archive_bytes = pages * J_PAGE;
    }
    lay_mod = mod;
    uint64_t sp = lay_out(k->task, entry, nmods);
    lay_mod = 1;
    uint64_t tmp = slot_new();
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, GT_BADGE_CON), "cap_mint (a stub's console)");
    for (unsigned i = 0; i < GT_FDS; i++) {
        must(j_cap_give(k->task, tmp, GT_SLOT_FD0 + i, J_R_SEND), "cap_give (a stub's console)");
    }
    must(j_cap_delete(tmp), "cap_delete (a stub's console)");
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, badge), "cap_mint (a stub's bootstrap)");
    must(j_cap_give(k->task, tmp, GT_SLOT_BOOT, J_R_SEND), "cap_give (a stub's bootstrap)");
    must(j_cap_delete(tmp), "cap_delete (a stub's bootstrap)");
    must(j_cap_give(mm_task, k->task, MM_S_ROOT + 1u + n, J_R_ALL), "cap_give (a stub, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, MM_S_ROOT + 1u + n);
    check(r.r[0] == MM_OK, "mm's ADOPT of a stub failed");
    if (mod == GT_MOD_STUBFS && stub_port[STUBREG_EXEC] != 0) {
        /* execstub's port, a start-up name of stubfs's: its
         * file_exec_paths passes the request on. */
        must(j_cap_give(k->task, stub_port[STUBREG_EXEC], GT_SLOT_EXEC, J_R_SEND | J_R_GRANT), "cap_give (execstub's port, to stubfs)");
    }
    if (mod == GT_MOD_VICTIM) {
        must(j_cap_give(k->task, stub_port[STUBREG_FS], GT_SLOT_CRDIR, J_R_SEND | J_R_GRANT), "cap_give (the second client's root directory)");
        must(j_cap_give(k->task, stub_port[STUBREG_FS], GT_SLOT_CWDIR, J_R_SEND | J_R_GRANT), "cap_give (its working directory)");
#ifdef GT_SIGV
        must(j_cap_give(k->task, stub_port[STUBREG_PROC2], GT_SLOT_PROC, J_R_SEND | J_R_GRANT), "cap_give (the second client's process port)");
        /* procstub's proof of the second client's task (GRANT alone; Phase
         * 7 step 6): its SIGCHLD's and proc_pid2task's. */
        must(j_cap_give(stub[1].task, k->task, GT_PROCSTUB_TASK2, J_R_GRANT), "cap_give (the second client's task, to procstub)");
#endif
    }
    must(j_thread_spawn(k->task, k->thread, entry, sp), "thread_spawn (a stub)");
    must(j_cap_give(k->task, k->task, 1, J_R_ALL), "cap_give (a stub's own)");
    must(j_cap_give(k->task, k->thread, 2, J_R_ALL), "cap_give (a stub's thread's)");
    worker_run(k, GT_PRIO, 10 * J_MS, 10 * J_MS);
}

/* stubfs (and with GT_PROC procstub) started and served until each has
 * handed over its port; the ports given to the program in `task`. */
static void stubs_start(uint64_t task, uint64_t nmods)
{
    if (nmods <= GT_MOD_ARCHIVE) {
        die("GT_FS needs six modules: mm, the program, its arguments, its stdin, stubfs, its archive");
    }
    uint64_t t0, now, ncpu;
    if (nmods > GT_MOD_EXECSTUB) {
        /* execstub first: stubfs is started with its port. */
        stub_start(3, GT_MOD_EXECSTUB, GT_BADGE_EXEC, nmods);
        must(j_clock(&t0, &ncpu), "clock");
        while (stub_port[STUBREG_EXEC] == 0) {
            must(j_clock(&now, &ncpu), "clock");
            if (now - t0 >= GT_WAIT_NS || stub_exited[3]) {
                die("execstub ended or never handed over its port");
            }
            serve_one(10u * J_MS);
        }
    }
    stub_start(0, GT_MOD_STUBFS, GT_BADGE_FS, nmods);
#ifdef GT_PROC
    if (nmods <= GT_MOD_PROCSTUB) {
        die("GT_PROC needs eight modules: execstub the seventh, procstub the eighth");
    }
    stub_start(1, GT_MOD_PROCSTUB, GT_BADGE_PROC, nmods);
#else
    stub_port[STUBREG_PROC] = ~0ull; /* none wanted */
#endif
#ifndef GT_SIGV
    stub_port[STUBREG_PROC2] = ~0ull; /* none wanted */
#endif
    must(j_clock(&t0, &ncpu), "clock");
    while (stub_port[STUBREG_FS] == 0 || stub_port[STUBREG_PROC] == 0 || stub_port[STUBREG_PROC2] == 0) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_WAIT_NS || stub_exited[0] || stub_exited[1]) {
            die("a stub ended or never handed over its port");
        }
        serve_one(10u * J_MS);
    }
    /* With GRANT, as a Mach send right can be passed on: glibc's rename
     * of a name in the root directory sends this very capability as the
     * call's argument (the start gave SEND alone: the kernel refused the
     * call, EIEIO). */
    must(j_cap_give(task, stub_port[STUBREG_FS], GT_SLOT_CRDIR, J_R_SEND | J_R_GRANT), "cap_give (the root directory)");
    must(j_cap_give(task, stub_port[STUBREG_FS], GT_SLOT_CWDIR, J_R_SEND | J_R_GRANT), "cap_give (the working directory)");
#ifdef GT_PROC
    must(j_cap_give(task, stub_port[STUBREG_PROC], GT_SLOT_PROC, J_R_SEND | J_R_GRANT), "cap_give (the process port)");
    /* procstub's proof of the program's task (Phase 7 step 6, the design's
     * item 5): GRANT alone, a capability that names the task and can't
     * control it; the proof its SIGCHLD carries, and what proc_pid2task
     * gives. */
    must(j_cap_give(stub[1].task, task, GT_PROCSTUB_TASK1, J_R_GRANT), "cap_give (the program's task, to procstub)");
    j_puts("glibcroot: stubfs and procstub started, their ports given\n");
#else
    j_puts("glibcroot: stubfs started, its root directory given (no process port)\n");
#endif
    /* The program's threads are those above the count from here on (the
     * stubs' are all there: stubfs starts its pagers' workers and its
     * no-senders threads before it hands over its port). */
    must(j_debug_counters(&run_base), "debug_counters");
#ifdef GT_FS_VICTIM
    stub_start(2, GT_MOD_VICTIM, GT_BADGE_VICTIM, nmods);
    victim_live = 1;
    run_base.threads += 1u; /* its one thread (no signal thread: no process port; with GT_SIGV it has
                             * one, but with GT_FS the count isn't what says the program ended) */
    j_puts("glibcroot: the second client started\n");
#endif
}

/* The second client destroyed, wherever it is (the program asks:
 * GT_BOOT_KILL): 0, or 1 if there is none. */
static uint64_t victim_kill(int mid_request)
{
    if (!victim_live) {
        return 1;
    }
    /* Where it is: stopped (a suspend ends no Call: 0010's amendment of
     * 2026-12-03) and its state word read. Asked for one inside a request
     * (the program's second word), it is destroyed only if its Call has
     * been received and not yet answered: a server has its request, and
     * its windows; else it goes on and the program asks again. Its loop
     * calls nobody but stubfs. */
    struct j_thread_regs regs = {0};
    uint64_t where = 0;
    if (j_thread_suspend(stub[2].thread) == J_OK && j_thread_read_regs(stub[2].thread, &regs) == J_OK) {
        where = J_RS_STATE(regs.r[J_RSTATE]);
    }
    if (mid_request && where != J_RS_BLOCKED_REPLY) {
        (void)j_thread_resume(stub[2].thread);
        return 2;
    }
    uint64_t e = j_task_destroy(stub[2].task);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
    (void)j_cap_delete(stub[2].thread);
    (void)j_cap_delete(stub[2].sc);
    (void)j_cap_delete(stub[2].task);
    victim_live = 0;
    run_base.threads -= 1u;
    j_puts("glibcroot: the second client destroyed at the program's asking");
    j_puts(where == J_RS_BLOCKED_REPLY  ? ", inside a request (its Call received, not yet answered)\n"
           : where == J_RS_BLOCKED_SEND ? ", its Call not yet received\n"
                                        : ", between two requests\n");
    return e;
}

/* mm's and the kernel's counts, for a program that checks that what it
 * did left nothing behind (glibctest's exec mode; GT_BOOT_COUNTS): WHICH 0
 * mm's tasks served, its free pages, the faults its records have; 1 the
 * kernel's objects, threads and spaces; 2 its leaves, mappings and the
 * pages lent for page tables in use. (Both are the root's alone to ask.) */
static uint64_t boot_counts(uint64_t which, struct j_msg *rep)
{
    struct j_counters c;
    if (which == 0) {
        struct j_msg r = ask(MM_REQ_STATUS, 0);
        rep->r[1] = r.r[1];
        rep->r[2] = r.r[2];
        rep->r[3] = r.r[3];
        return r.r[0] == MM_OK ? 0 : 1;
    }
    if (which > 2u || j_debug_counters(&c) != J_OK) {
        return 1;
    }
    rep->r[1] = which == 1 ? c.objects : c.leaves;
    rep->r[2] = which == 1 ? c.threads : c.mappings;
    rep->r[3] = which == 1 ? c.spaces : c.table_pages;
    return 0;
}

/* execstub destroyed while it serves a request (the program asks:
 * GT_BOOT_KILL with 2; glibctest's exec mode): 0; 1 if there is none; 2 if
 * its thread is waiting for a request (the program asks again). In a
 * request it is in a Call of its own, to stubfs or to mm. With ANYWHERE
 * (GT_BOOT_KILL with 3) it is destroyed wherever it is: on one CPU a
 * request of execstub's runs from its first call to its answer without
 * the asking program having the CPU, so the program never finds it inside
 * one. */
static uint64_t execstub_kill(int anywhere)
{
    if (stub[3].task == 0 || stub_port[STUBREG_EXEC] == 0) {
        return 1;
    }
    struct j_thread_regs regs = {0};
    uint64_t where = 0;
    if (j_thread_suspend(stub[3].thread) == J_OK && j_thread_read_regs(stub[3].thread, &regs) == J_OK) {
        where = J_RS_STATE(regs.r[J_RSTATE]);
    }
    int inside = where == J_RS_BLOCKED_REPLY || where == J_RS_BLOCKED_SEND;
    if (!inside && !anywhere) {
        (void)j_thread_resume(stub[3].thread);
        return 2;
    }
    uint64_t e = j_task_destroy(stub[3].task);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
    (void)j_cap_delete(stub[3].thread);
    (void)j_cap_delete(stub[3].sc);
    (void)j_cap_delete(stub[3].task);
    stub[3].task = 0;
    j_puts(inside ? "glibcroot: execstub destroyed at the program's asking, inside a request\n"
                  : "glibcroot: execstub destroyed at the program's asking, between requests\n");
    return e;
}

/* stubfs destroyed (the program asks: GT_BOOT_KILL with 4; glibctest's
 * recover mode, Phase 7 step 8): every descriptor the program has on it,
 * and its current and root directories, are a dead server's from then on.
 * 0; 1 if there is none. */
static uint64_t stubfs_kill(void)
{
    if (stub[0].task == 0) {
        return 1;
    }
    uint64_t e = j_task_destroy(stub[0].task);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
    (void)j_cap_delete(stub[0].thread);
    (void)j_cap_delete(stub[0].sc);
    (void)j_cap_delete(stub[0].task);
    stub[0].task = 0;
    j_puts("glibcroot: stubfs destroyed at the program's asking\n");
    return e;
}

/* ---- the program started through execstub (Phase 7 step 7, item 8) ----
 *
 * With execstub in the image the loader doesn't touch the program: its
 * task is made empty and adopted by mm, the root asks mm for its builder
 * and stubfs to run the archive's GT_PROGRAM there (file_exec_paths, as
 * execve does: its ports the slots the root filled), and starts its thread
 * where mm says. So the program's memory is mm's from its first page, and
 * a fork copies all of it. The call is made by a second thread: stubfs and
 * execstub print through the console, which this one serves. */
/* (fs.defs' user stubs measure their strings with it; the root has no
 * libc.) */
size_t strnlen(const char *s, size_t max);
size_t strnlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n] != 0) {
        n++;
    }
    return n;
}
int root_dir_lookup(uint32_t dir, const char *name, int flags, uint32_t mode, int *retry, char *retry_name,
                    uint32_t *result);
int root_file_exec_paths(uint32_t file, uint32_t task, int flags, const char *path, const char *abspath,
                         const char *argv, uint32_t argv_n, const char *envp, uint32_t envp_n,
                         const uint32_t *fds, int fds_poly, uint32_t fds_n, const uint32_t *ports, int ports_poly,
                         uint32_t ports_n, const int *ints, uint32_t ints_n, const uint32_t *dealloc,
                         uint32_t dealloc_n, const uint32_t *destroy, uint32_t destroy_n);
static char exec_argv[GT_ARGS_MAX + 512u], exec_envp[GT_ARGS_MAX + 512u];
static uint32_t exec_argv_n, exec_envp_n;
static uint64_t exec_builder;
static volatile int exec_done;
static int exec_err, exec_step;
static __attribute__((aligned(16))) uint8_t exec_stack[65536];

/* Module 2's arguments and environment as file_exec_paths takes them:
 * the strings one after another. (put_args lays them out in `page`, for
 * the loader's block; taken from there.) */
static void exec_args(uint64_t nmods)
{
    clear();
    uint64_t s = 512u;
    uint64_t av[GT_ARGS_WORDS];
    (void)put_args(nmods, &s, av);
    unsigned i = 0;
    for (unsigned part = 0; part < 2u; part++, i++) {
        char *to = part == 0 ? exec_argv : exec_envp;
        uint32_t n = 0;
        for (; av[i] != 0; i++) {
            const uint8_t *from = page + (av[i] - GT_BLOCK_VA);
            do {
                to[n++] = (char)*from;
            } while (*from++ != 0);
        }
        *(part == 0 ? &exec_argv_n : &exec_envp_n) = n;
    }
}

static void exec_client(void)
{
    must(j_ipc_buffer(cbuf), "ipc_buffer (client)");
    static char retry_name[1024];
    static uint32_t ports[INIT_PORT_MAX], fds[GT_FDS];
    static int ints[INIT_INT_MAX];
    uint32_t file = 0;
    int retry = 0;
    ports[INIT_PORT_BOOTSTRAP] = GT_SLOT_BOOT;
    ports[INIT_PORT_CRDIR] = GT_SLOT_CRDIR;
    ports[INIT_PORT_CWDIR] = GT_SLOT_CWDIR;
#ifdef GT_PROC
    ports[INIT_PORT_PROC] = GT_SLOT_PROC;
#endif
    ints[INIT_UMASK] = 022;
    for (unsigned i = 0; i < GT_FDS; i++) {
        fds[i] = GT_SLOT_FD0 + i;
    }
    exec_step = 1;
    /* O_READ | O_EXEC (glibc's bits/fcntl.h: 1 and 4). */
    int e = root_dir_lookup((uint32_t)stub_port[STUBREG_FS], GT_PROGRAM, 1 | 4, 0, &retry, retry_name, &file);
    if (e == 0) {
        exec_step = 2;
        e = root_file_exec_paths(file, (uint32_t)exec_builder, 0, "/" GT_PROGRAM, "/" GT_PROGRAM, exec_argv,
                                 exec_argv_n, exec_envp, exec_envp_n, fds, 19, GT_FDS, ports, 19, INIT_PORT_MAX,
                                 ints, INIT_INT_MAX, 0, 0, 0, 0);
        (void)j_cap_delete(file);
    }
    exec_err = e;
    exec_done = 1;
    for (;;) {
        sleep_ns(1000u * J_MS);
    }
}

/* The program in k->task (empty, adopted: mm's badge for it) built; its
 * entry and stack pointer. */
static void exec_start(uint64_t badge, uint64_t *entry, uint64_t *sp)
{
    landing();
    struct j_msg m = {.r = {MM_REQ_BUILDER, badge, 0, 0}};
    must(j_call(mm_root, &m, J_FOREVER), "call (mm)");
    check(m.r[0] == MM_OK && J_CAPS_COUNT(m.caps) == 1, "mm's BUILDER failed");
    exec_builder = J_CAPS_SLOT(m.caps, 0);
    landed(m.caps);
    for (unsigned i = 0; i < CLIENT_SLOTS; i++) {
        cslot[i] = slot_new();
    }
    uint64_t ct = slot_new(), csc = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, ct, (uint64_t)(uintptr_t)exec_client,
                        (uint64_t)(uintptr_t)(exec_stack + sizeof exec_stack - 8u)),
         "thread_spawn (client)");
    must(j_sc_create(csc, GT_PRIO, 10 * J_MS, 10 * J_MS), "sc_create (client)");
    must(j_sc_bind(csc, ct), "sc_bind (client)");
    uint64_t t0, now, ncpu;
    must(j_clock(&t0, &ncpu), "clock");
    while (!exec_done) {
        must(j_clock(&now, &ncpu), "clock");
        if (now - t0 >= GT_WAIT_NS || stub_exited[0] || stub_exited[3]) {
            die("the program's start through execstub never ended, or a stub ended");
        }
        serve_one(J_MS);
    }
    must(j_thread_kill(ct), "thread_kill (client)");
    must(j_cap_delete(ct), "cap_delete (client)");
    must(j_cap_delete(csc), "cap_delete (client's context)");
    if (exec_err != 0) {
        j_puts(exec_step == 1 ? "glibcroot: no /" GT_PROGRAM " in stubfs's archive: dir_lookup's error "
                              : "glibcroot: file_exec_paths of /" GT_PROGRAM " failed: error ");
        j_putu((uint32_t)exec_err);
        j_puts("\n");
        die("the program could not be started through execstub");
    }
    m = (struct j_msg){.r = {MM_REQ_BUILDER_DONE, badge, MM_CLONE_KEEP, 0}};
    must(j_call(mm_root, &m, J_FOREVER), "call (mm)");
    check(m.r[0] == MM_OK, "mm's BUILDER_DONE failed");
    *entry = m.r[1];
    *sp = m.r[2];
    must(j_cap_delete(exec_builder), "cap_delete (the builder)");
    j_puts("glibcroot: the program built by execstub from /" GT_PROGRAM " (stubfs's archive)\n");
}

/* The stubs destroyed, and the root's capabilities to them and their
 * ports deleted. */
static void stubs_end(void)
{
    if (victim_live) {
        (void)victim_kill(0);
    }
    for (unsigned n = 0; n < 4u; n++) {
        if (stub[n].task == 0 || n == 2u) {
            continue; /* (the second client: above) */
        }
        (void)j_task_destroy(stub[n].task);
        (void)j_cap_delete(stub[n].thread);
        (void)j_cap_delete(stub[n].sc);
        (void)j_cap_delete(stub[n].task);
    }
    (void)j_cap_delete(stub_port[STUBREG_FS]);
    if (stub_port[STUBREG_EXEC] != 0) {
        (void)j_cap_delete(stub_port[STUBREG_EXEC]);
    }
#ifdef GT_PROC
    (void)j_cap_delete(stub_port[STUBREG_PROC]);
#endif
#ifdef GT_SIGV
    (void)j_cap_delete(stub_port[STUBREG_PROC2]);
#endif
    for (unsigned i = 0; i < 2u; i++) {
        if (land[i] != 0) {
            (void)j_cap_delete(land[i]); /* empty, or a capability nobody took */
        }
    }
}
#else
static struct j_counters run_base;
#endif

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free)
{
    ld_init(pool_first, pool_n, mod_first, first_free);
    if (nmods < 2) {
        die("needs two modules: mm, a glibc program");
    }
    test_init();
    start_mm();
    expect_mm(0, HOST_POOL_PAGES, "a fresh mm isn't empty");
    struct j_counters base;
    must(j_debug_counters(&base), "debug_counters");

    run_base = base; /* the count without the program's threads */
    struct worker k;
    k.task = slot_new();
    k.thread = slot_new();
    k.sc = slot_new();
    uint64_t entry = 0, sp = 0;
#ifdef GT_FS
    int by_exec = nmods > GT_MOD_EXECSTUB;
#else
    int by_exec = 0;
#endif
    if (by_exec) {
#ifdef GT_FS
        /* Empty: execstub builds it, below. */
        must(j_task_create(GT_DONATION, k.task), "task_create (the program, empty)");
        /* Its page tables' pages lent, as the loader lends them to a task
         * it loads (0021): mm maps with its own, but what the program maps
         * itself (glibc's kernel regions: its IPC buffers, its windows)
         * needs these. Without them a fork lost the words of every reply
         * to its parent (the buffers then come from private memory, which
         * a clone makes read-only). */
        ld_tables(k.task);
        exec_args(nmods);
#endif
    } else {
        entry = ld_load_quota(1, k.task, GT_DONATION);
        sp = lay_out(k.task, entry, nmods);
    }
    map_stdin(nmods);
    root_ep_c = slot_new();
    must(j_obj_create(J_ENDPOINT, root_ep_c), "obj_create (console)");
    must(j_ipc_buffer(ipc_buf), "ipc_buffer");
    uint64_t tmp = slot_new();
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, GT_BADGE_CON), "cap_mint (console)");
    for (unsigned i = 0; i < GT_FDS; i++) {
        must(j_cap_give(k.task, tmp, GT_SLOT_FD0 + i, J_R_SEND | J_R_GRANT), "cap_give (console)");
    }
    must(j_cap_delete(tmp), "cap_delete (console)");
    must(j_cap_mint(root_ep_c, tmp, J_R_SEND | J_R_GRANT, GT_BADGE_BOOT), "cap_mint (bootstrap)");
    must(j_cap_give(k.task, tmp, GT_SLOT_BOOT, J_R_SEND), "cap_give (bootstrap)");
    must(j_cap_delete(tmp), "cap_delete (bootstrap)");
    must(j_cap_give(mm_task, k.task, MM_S_ROOT, J_R_ALL), "cap_give (the program, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, MM_S_ROOT);
    check(r.r[0] == MM_OK, "mm's ADOPT failed");
#ifdef GT_TREE_TASKS
    /* Phase 7 step 6 (glibctest's fork mode): the program's tree may have
     * GT_TREE_TASKS tasks, its children among them, past mm's default of
     * half its records (0028); its pages' ceiling and reservation as mm
     * gives every tree (half the pool, MM_TREE_RESERVE). */
    {
        struct j_msg l = {.r = {MM_REQ_SET_LIMIT, r.r[1],
                                (uint64_t)(HOST_POOL_PAGES / 2u) << 32 | MM_TREE_RESERVE, GT_TREE_TASKS}};
        must(j_call(mm_root, &l, J_FOREVER), "call (mm)");
        check(l.r[0] == MM_OK, "mm's SET_LIMIT failed");
    }
#endif
#ifdef GT_FS
    stubs_start(k.task, nmods);
    if (by_exec) {
        exec_start(r.r[1], &entry, &sp);
    }
#endif
    must(j_thread_spawn(k.task, k.thread, entry, sp), "thread_spawn (the program)");
    must(j_cap_give(k.task, k.task, 1, J_R_ALL), "cap_give (the task's own)");
    must(j_cap_give(k.task, k.thread, 2, J_R_ALL), "cap_give (its thread's)");
    j_puts("glibcroot: started\n");
    worker_run(&k, GT_PRIO, 10 * J_MS, 10 * J_MS);
#ifdef GT_HELLO
    {
        node_cap = slot_new();
        must(j_cap_mint(root_ep_c, node_cap, J_R_SEND | J_R_GRANT, GT_BADGE_NODE), "cap_mint (node)");
        /* Its fsys_startup first, served as any other message. */
        uint64_t h0, hn, hc;
        must(j_clock(&h0, &hc), "clock");
        while (hello_control == 0) {
            must(j_clock(&hn, &hc), "clock");
            if (hn - h0 >= GT_WAIT_NS) {
                die("hello never sent fsys_startup");
            }
            /* Ended before it: say how, not wait for the time limit. */
            struct j_counters hl;
            must(j_debug_counters(&hl), "debug_counters");
            if (hl.threads <= base.threads) {
                j_puts("hello: ended before fsys_startup, ");
                if (exited) {
                    j_puts("exit status ");
                    j_putu(exit_status);
                    j_puts("\n");
                } else {
                    j_puts("no exit status\n");
                }
                die("hello ended before fsys_startup");
            }
            serve_one(10u * J_MS);
        }
        j_puts("hello: fsys_startup ok\n");
        hello_thread = k.thread;
#ifdef GT_PAGER
        pager_run(&k, &base);
#else
        hello_run(k.task, k.thread);
#endif
    }
#endif

    /* It ends itself (exit: its task destroyed, its threads with it), or
     * a fault ends it: one mm passes on (0027) ends the task, since glibc
     * names no exception handler yet (Phase 7's signal thread); one mm
     * can't serve (no page) ends the thread, and its last thread's end is
     * the program's. Not its first thread's
     * end: that one may pthread_exit while others go on. Watched by the
     * kernel's count of live threads, above base's while one of the
     * program's is; its first thread's registers read for a TIMEOUT
     * (which leaves a wait it is in alone: a suspend would abort it,
     * E_ABORTED, glibc's EINTR). */
    uint64_t t0, now, ncpu;
    must(j_clock(&t0, &ncpu), "clock");
    struct j_thread_regs regs;
    struct j_counters live;
#ifdef GT_FS
    uint64_t still_since = t0, still_threads = 0;
#endif
    for (;;) {
        must(j_debug_counters(&live), "debug_counters");
        must(j_clock(&now, &ncpu), "clock");
#ifdef GT_FS
        /* With stubfs the count says nothing of the program: stubfs's
         * pagers' threads come as mm's requests need them (libports'
         * pool) and go when idle. Its end is its exit's report (_exit.c
         * reports every exit) and its first thread gone; or, with no
         * report (a fault ended it), its first thread gone and the count
         * of threads still for two seconds. */
        int gone = j_thread_read_regs(k.thread, &regs) != J_OK;
        if (gone && exited) {
            break;
        }
        /* (After an execve the first thread is gone and the program goes
         * on: only its exit's report ends the wait, or the time limit.) */
        if (!gone || live.threads != still_threads || execd) {
            still_threads = live.threads;
            still_since = now;
        } else if (now - still_since >= 2000u * J_MS) {
            break;
        }
#else
        (void)execd; /* (no stubfs: no program to exec; read for the compiler) */
        if (live.threads <= run_base.threads) {
            break;
        }
#endif
        if (now - t0 >= GT_WAIT_NS) {
            /* Where its first thread is, for llvm-addr2line. */
            if (j_thread_read_regs(k.thread, &regs) == J_OK) {
                j_puts("glibcroot: TIMEOUT, its first thread at pc ");
                j_putu(regs.pc);
                j_puts(", sp ");
                j_putu(regs.sp);
                j_puts("\n");
            } else {
                j_puts("glibcroot: TIMEOUT, its first thread gone\n");
            }
            j_exit(1);
        }
        serve_one(10u * J_MS); /* a message, or 10 ms */
    }
    j_puts("glibcroot: the program ended\n");
    if (exited) {
        /* _hurd_exit's: W_EXITCODE (code, 0), or a signal's number. */
        j_puts("glibcroot: exit status ");
        j_putu(exit_status);
        j_puts(", code ");
        j_putu((exit_status >> 8) & 0xffu);
        j_puts("\n");
    } else {
        j_puts("glibcroot: no exit status\n");
    }
    /* Its threads gone without exit: the task may still be there (mm holds
     * a capability to it), so it is destroyed here, as exit would have (a
     * task a passed fault ended is gone already: E_GONE, ignored). */
#ifdef JOIST_FORK_TIMING
    (void)ask(MM_REQ_TIMING, 0); /* each clone's stamps, printed (mm.c) */
#endif
    (void)j_task_destroy(k.task);
    (void)j_cap_delete(k.thread);
    (void)j_cap_delete(k.sc);
    (void)j_cap_delete(k.task);
#ifdef GT_FS
#ifdef GT_SIGV
    /* The second client ends by the program's signals: that is the test. */
    check(!stub_exited[0] && !stub_exited[1] && !stub_exited[3], "a stub ended before the program");
#else
    check(!stub_exited[0] && !stub_exited[1] && !stub_exited[2] && !stub_exited[3], "a stub ended before the program");
#endif
    stubs_end();
#endif
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
#ifdef GT_FS
    /* (A little after: the stubs' deaths reach mm by its watcher.) */
    expect_mm_soon(0, HOST_POOL_PAGES, "mm didn't forget the program and the stubs, or lost pages", 200u, 5u * J_MS);
#else
    expect_mm(0, HOST_POOL_PAGES, "mm didn't forget the program, or lost pages");
#endif
    struct j_counters c;
    must(j_debug_counters(&c), "debug_counters");
    check(c.spaces == base.spaces && c.threads == base.threads, "the program left a space or a thread");
    j_puts("glibcroot: all ok\n");
    j_exit(0);
}
