#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# selftest.sh - boot test builds of the kernel that misbehave on purpose and
# check it reports each case correctly (Phase 2 steps 2, 4, 6, 7 and 8). Each variant is
# built with -DJOIST_SELFTEST=N in its own build directory and booted under
# BIOS; QEMU's exit status is (kernel code << 1) | 1.
# usage: test/selftest.sh   (from kernel/)
#        P53=1 test/selftest.sh   boot each on the P53's own CPU instead
#                                 (../tools/p53/boot.sh, docs/testbed.md)
fail=0
boot() { # ISO LOG: boot it, return QEMU's exit status
    if [ -n "${P53:-}" ]; then
        ../tools/p53/boot.sh "$1" bios 60 "$2"
    else
        timeout ${tmo:-${QEMU_TIMEOUT:-60}} qemu-system-x86_64 -M q35 -m ${mem:-256M} ${cpu:+-cpu $cpu} ${smp:+-smp $smp} -cdrom "$1" -display none -no-reboot \
            -serial file:"$2" -device isa-debug-exit,iobase=0xf4,iosize=0x04
    fi
}
run() { # N EXPECTED_STATUS "grep pattern"...   (N numeric: a kernel selftest
       #  build; N a name: the normal kernel with user/N as the root task)
    n=$1; want=$2; shift 2
    ub="-fsanitize=undefined -fsanitize-trap=undefined"
    mods=""; uextra=""; ubuild=build; ksizes=""; cpu=""; smp=""; tmo=""; xmake=""; mmflags=""; mem=""; xscript=""
    chk="-DRUN_CHECK_INVARIANTS"
    # Phase 3 step 9: NAME on 2 or 4 CPUs (smp2-NAME, smp4-NAME); with
    # "kvm" before the count, on the real CPU's (kvm-smp4-NAME), where
    # they truly run at once; with "chk-" first, on a kernel that checks
    # every invariant before every exit to user mode. Phase 4's exit:
    # kvm-smp1-NAME, on one of the real CPU's.
    full=$n
    case $n in chk-*) n=${n#chk-}; ;; esac
    case $n in kvm-smp[124]-*) cpu="host -enable-kvm"; n=${n#kvm-} ;; esac
    case $n in smp[124]-*) smp=${n%%-*}; smp=${smp#smp}; n=${n#smp[124]-} ;; esac
    # One build per kernel and root task, whatever machine it is booted on;
    # one log per run.
    case $full in chk-*) b=build/selftest-chk-$n ;; *) b=build/selftest-$n ;; esac
    log=$b/serial.log
    [ "$full" = "$n" ] || log=$b/serial-$full.log
    gmods="mm glibctest glibcargs glibcstdin"; gwin_k="-DRUN_POOL_PAGES=2048u"; gwin_u="-DGT_POOL_PAGES=2048u -DGT_MM_TABLES=8u"
    gmm="-DMM_MAX_TASKS=16u -DMM_TASK_PAGES=1024u -DMM_PAGES=2048u"
    big="-DJOIST_MAX_OBJECTS=8192u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=128u -DJOIST_MAX_LEAVES=256u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u -DROOT_BUDGET=16384u"
    case $n in
    # Phase 3 step 4: the root task loads pong and ping from boot modules.
    pingpong) kextra=""; root=root; mods="pong ping" ;;
    pingpong-long) kextra=""; root=root; mods="pong ping"; uextra="-DPING_ROUNDS=200000u"; ubuild=build/long ;;
    pingpong-buf) kextra=""; root=root; mods="pong ping"; uextra="-DPING_WORDS=512u -DPING_ROUNDS=20000u"; ubuild=build/buf ;;
    ubsan-pingpong) kextra="$ub"; root=root; mods="pong ping" ;;
    # Phase 3 step 5: the scheduler test's root task and its workers.
    sched) kextra=""; root=schedroot; mods="worker" ;;
    ubsan-sched) kextra="$ub"; root=schedroot; mods="worker" ;;
    # Phase 3 step 7: the destruction test, and the same on a kernel built
    # never to preempt a cascade, which must fail it.
    # All three with larger tables than the default kernel's, so that a
    # cascade is long enough to measure against ($big).
    cascade) kextra=""; root=cascaderoot; mods="worker"; ksizes=$big ;;
    ubsan-cascade) kextra="$ub"; root=cascaderoot; mods="worker"; ksizes=$big ;;
    cascade-nopreempt) kextra="-DRUN_PREEMPT_SLOTS=0u"; root=cascaderoot; mods="worker"; ksizes=$big ;;
    # Phase 3 step 8: the same tests on the real CPU through KVM, which has
    # PCID (QEMU's emulated CPUs have none): there a switch of address space
    # keeps the TLB. Skipped, and said so, where there is no /dev/kvm.
    pcid-fault) kextra=""; root=faultroot; mods="faulter"; cpu="host -enable-kvm" ;;
    pcid-pingpong) kextra=""; root=root; mods="pong ping"; cpu="host -enable-kvm" ;;
    pcid-cascade) kextra=""; root=cascaderoot; mods="worker"; ksizes=$big; cpu="host -enable-kvm" ;;
    # Phase 3 step 8: the IPC benchmark. Under emulation it only has to run;
    # on the real CPU (KVM) its medians are held against the baseline.
    bench) kextra=""; root=benchroot; mods="ipcbench" ;;
    bench-gate) kextra=""; root=benchroot; mods="ipcbench"; cpu="host -enable-kvm" ;;
    # Phase 3 step 6: the fault test's root task and its faulters.
    fault) kextra=""; root=faultroot; mods="faulter" ;;
    ubsan-fault) kextra="$ub"; root=faultroot; mods="faulter" ;;
    smp) kextra=""; root=smproot; mods="worker" ;;
    # Phase 3's exit: the memory-growth test (fewer rounds under emulation).
    grow) kextra=""; root=growroot; mods="fuzzchild"; uextra="-DGROW_ROUNDS=8u"; ubuild=build/grow8 ;;
    grow40) kextra=""; root=growroot; mods="fuzzchild" ;;
    # Phase 3's exit: the fault-injection test, a build per seed
    # (faultinj-SEED).
    faultinj-[0-9]*) kextra=""; root=faultinj; mods="fiworker"; uextra="-DFAULTINJ_SEED=${n#faultinj-}"
        ubuild=build/faultinj-${n#faultinj-} ;;
    # Phase 4 step 6: the memory manager (servers/mm) and its clients. (The
    # root keeps every program image it loads: 16 MiB since Phase 7 step 7's
    # built children, as the runs with files below.)
    mmroot) kextra="-DRUN_POOL_PAGES=1024u"; root=mmroot; mods="mm mmclient" ;;
    # Phase 7 step 6: a fork of file mappings (mmroot with pagerd, its third
    # module, and mmclient's file roles; the pool as pageroot's, for them).
    # 0023's amendment of 2026-12-25: mm collects a task when it dies
    # (mmroot's test_gone and test_killloop alone, nothing else running).
    mmroot-gone) kextra="-DRUN_POOL_PAGES=1024u"; root=mmroot; mods="mm mmclient"; uextra="-DMMROOT_GONE"; ubuild=build/mmroot-gone ;;
    mmroot-killloop) kextra="-DRUN_POOL_PAGES=1024u"; root=mmroot; mods="mm mmclient"; uextra="-DMMROOT_KILLLOOP"; ubuild=build/mmroot-killloop ;;
    mmroot-files) kextra="-DRUN_POOL_PAGES=1024u"; root=mmroot; mods="mm mmclient pagerd"; tmo=600; uextra="-DMMC_FILES"; ubuild=build/mmroot-files ;;
    # Phase 6 step 6: mm's file pages under stress (user/pageroot): mm, the
    # synthetic pager (user/pagerd) and mmclient's file roles.
    # mmclient's file roles only in this build (-DMMC_FILES: mmclient.c).
    # The root keeps every program image it loads (step 3's note): its pool
    # doubled to 16 MiB for the clients and pagers of step 7's write_lock test.
    pageroot) kextra="-DRUN_POOL_PAGES=1024u"; root=pageroot; mods="mm pagerd mmclient"; tmo=600; uextra="-DMMC_FILES"; ubuild=build/pageroot ;;
    # Phase 4's exit: fork trees through mm under stress (user/cowstress);
    # cow3, three rounds, for emulation and the checking kernel. Longer than
    # the usual time limit.
    cow3) kextra=""; root=cowstress; mods="mm cowworker"; uextra="-DCOW_ROUNDS=3u"; ubuild=build/cow3
        tmo=600 ;;
    cowstress) kextra=""; root=cowstress; mods="mm cowworker"; tmo=600 ;;
    # Phase 5 step 7: the first glibc program (user/glibcroot starts it),
    # built outside with the cross-built glibc: GLIBCTEST names its ELF.
    # Phase 5 step 9: with its arguments and a stdin of 200 KiB (modules 2
    # and 3, user/Makefile's glibcargs and glibcstdin), read at once through
    # its write window; the window region's first extent is 256 pages, and
    # Phase 5 step 11: malloc's break a region too, 256 pages by the test's
    # first malloc check, so the program may have 1024 pages (mm's
    # MM_TASK_PAGES; its tree half of mm's pool): the root's frames are 2048
    # pages, mm's pool one of them (MM_PAGES), with 8 more pages for mm's
    # own tables (its pool's mapping spans 4).
    glibc) kextra="$gwin_k"; root=glibcroot; mods="$gmods"; uextra="$gwin_u"; ubuild=build/glibc; mmflags="$gmm"
        [ -n "${GLIBCTEST:-}" ] || { echo "selftest $full: SKIPPED (GLIBCTEST unset: tools/phase5/glibc-test.sh)"; return; } ;;
    # Phase 5 step 8: the same, with the TSC's clock stopping 300 ms after
    # it starts (before the root task runs), as it was seen to under KVM in
    # KVM: glibc's sleeps, locks and threads must still reach their
    # deadlines, by the timer's interrupts (run.c's timer_fired).
    glibc-clockstop) kextra="-DAPIC_CLOCK_STOP_NS=300000000u $gwin_k"; root=glibcroot; mods="$gmods"; uextra="$gwin_u"
        ubuild=build/glibc; mmflags="$gmm"
        [ -n "${GLIBCTEST:-}" ] || { echo "selftest $full: SKIPPED (GLIBCTEST unset: tools/phase5/glibc-test.sh)"; return; } ;;
    # Phase 7 step 3: glibctest's "abort" mode (user/glibctest/abort.c):
    # Joist's glibc locks as critical sections, and blocked waits ended by
    # thread_abort, a thread of the test playing the signal thread. The
    # glibc runs' pool and mm; its arguments its own (GLIBC_MODE), so a
    # user build of its own.
    glibc-abort) kextra="$gwin_k"; root=glibcroot; mods="$gmods"; uextra="$gwin_u"; ubuild=build/glibc-abort; mmflags="$gmm"
        xmake="GLIBC_MODE=abort"; tmo=180
        [ -n "${GLIBCTEST:-}" ] || { echo "selftest $full: SKIPPED (GLIBCTEST unset: tools/phase5/glibc-test.sh)"; return; } ;;
    # Phase 5 step 10: the Hurd's trans/hello (tools/phase5/hello.sh: HELLO
    # names its ELF, beside it HELLO.helloroot.o), started and attached by
    # glibcroot, which is its first client; the console glibc's tests use.
    trivfs) kextra=""; root=glibcroot; mods="mm glibctest"; uextra="-DGT_HELLO"; ubuild=build/trivfs
        [ -n "${HELLO:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (HELLO or GLIBCTEST unset: tools/phase5/hello.sh)"; return; }
        xmake="GLIBCTEST=$HELLO GLIBC_CONSOLE=$GLIBCTEST.console.o GLIBC_HELLO=$HELLO.helloroot.o" ;;
    # Phase 6 step 8: libpager's test translator (user/pagertr; tools/phase6/
    # pagertr.sh: PAGERTR names the directory of its pagertr.elf and
    # pagertest.elf), attached by glibcroot (GT_PAGER) as hello is (its
    # side of the protocols HELLO.helloroot.o), its client a second glibc
    # program; the glibc runs' pool and mm. pagertr-bench: the client
    # measures instead (the design's item 7). The root splits a frame for
    # each page of two glibc programs: its quota, 4096 by default, grows by
    # what MM_CHILD_QUOTA 128 (32 before Phase 7 step 7) takes of it for
    # mm's 16 tasks, 16 * 96.
    pagertr|pagertr-bench) kextra="$gwin_k -DROOT_BUDGET=5632u"; root=glibcroot; mods="mm glibctest pagertest"
        uextra="-DGT_PAGER $gwin_u"; ubuild=build/pagertr; mmflags="$gmm"; tmo=600
        [ "$n" = pagertr-bench ] && { uextra="$uextra -DGT_PAGER_BENCH"; ubuild=build/pagertr-bench; }
        [ -n "${PAGERTR:-}" ] && [ -n "${HELLO:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (PAGERTR, HELLO or GLIBCTEST unset: tools/phase6/pagertr.sh)"; return; }
        xmake="GLIBCTEST=$PAGERTR/pagertr.elf GLIBC_CONSOLE=$GLIBCTEST.console.o GLIBC_HELLO=$HELLO.helloroot.o PAGERTEST=$PAGERTR/pagertest.elf" ;;
    # Phase 7 step 4: the stub filesystem (user/stubfs; decision 0034, the
    # plan's design of step 4) under glibctest's "files" mode (user/
    # glibctest/files.c). STUBFS names the directory tools/phase7/stubs.sh
    # built (stubfs.elf, stubfs-extra.elf, fsroot.o); glibcroot built with
    # GT_FS starts stubfs with the archive (user/Makefile's fsarchive, with
    # its /big.bin of more than 8 MiB) and gives the program its root, with
    # GT_FS_VICTIM a second client as well. Since Phase 7 step 7 execstub
    # is a module too (before procstub, where there is one), and the
    # program is started through it from the archive's /bin/program (the
    # design's item 8), not by the root's loader. The pool and mm's sizes are for
    # the read of all of /big.bin in one call (the bytes and the window);
    # the kernel's sizes the large ones ($big: 8192 objects, the root's
    # quota 16384): the root loads three glibc programs (the program,
    # stubfs, the second client), a frame of its own a page of each, more
    # than the 2048 objects and the quota of 4096 it has otherwise.
    # stubfs-extra: the stubfs with the first one's 8 other routines
    # (STUBFS_EXTRA), "filesextra".
    stubfs|stubfs-extra) kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=20480u"; root=glibcroot
        mods="$gmods stubfs fsarchive execstub"; uextra="-DGT_FS -DGT_FS_VICTIM -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=16384u -DGT_MM_TABLES=80u"
        mmflags="-DMM_MAX_TASKS=4u -DMM_TASK_PAGES=16384u -DMM_PAGES=16384u"; ubuild=build/stubfs; tmo=1500
        ksizes=$big
        [ -n "${STUBFS:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (STUBFS or GLIBCTEST unset: tools/phase7/stubs.sh)"; return; }
        xmake="GLIBC_MODE=files STUBS=$STUBFS"
        [ "$n" = stubfs-extra ] && { uextra="-DGT_FS -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=16384u -DGT_MM_TABLES=80u"; ubuild=build/stubfs-extra
            xmake="GLIBC_MODE=filesextra STUBS=$STUBFS STUBFS_ELF=stubfs-extra"; } ;;
    # Phase 7 step 5: signals (the plan's design of step 5, item 6) under
    # glibctest's "signals" mode (user/glibctest/signals.c): the stubfs
    # runs' arrangement with procstub a module too, started as "procstub
    # 2" (GT_PROC, GT_SIGV): the program has a process port, so glibc
    # starts its signal thread, and the root's second program is
    # "glibctest sigvictim", procstub's second process. sigbomb: the same
    # image alone ("glibctest sigbomb": a handler whose stack isn't there;
    # the program ends by SIGILL). sigoom: the same image alone again
    # ("glibctest sigoom": more pages written than mm lets a task have;
    # the program ends by SIGBUS).
    signals|sigbomb|sigoom) kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=20480u"; root=glibcroot
        mods="$gmods stubfs fsarchive execstub procstub"
        uextra="-DGT_FS -DGT_PROC -DGT_FS_VICTIM -DGT_SIGV -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=16384u -DGT_MM_TABLES=64u"
        # MM_REGIONS and GT_MM_TABLES: 768 and 240 until Phase 7 step 5,
        # part 2 (the program makes about 240 threads in its life, and
        # htl never freed a thread's stack: two regions each). With the
        # stacks freed the mode passes with 40 regions and fails with 32
        # (few of its threads live at once; the idle stacks are unmapped
        # when mm has no room), and mm starts with 44 pages for its own
        # tables and not with 40: 64 of each.
        mmflags="-DMM_MAX_TASKS=5u -DMM_TASK_PAGES=16384u -DMM_PAGES=16384u -DMM_REGIONS=64u"; ubuild=build/signals; tmo=1500
        ksizes=$big
        [ -n "${STUBFS:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (STUBFS or GLIBCTEST unset: tools/phase7/stubs.sh)"; return; }
        xmake="GLIBC_MODE=signals STUBS=$STUBFS"
        [ "$n" != signals ] && { uextra="-DGT_FS -DGT_PROC -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=16384u -DGT_MM_TABLES=64u"; ubuild=build/$n
            xmake="GLIBC_MODE=$n STUBS=$STUBFS"; } ;;
    # Phase 7 step 5, part 2: threads' stacks freed (the plan's design of
    # it, item 9) under glibctest's "stacks" mode (user/glibctest/stacks.c):
    # sigbomb's arrangement (stubfs and procstub, a process port: the
    # guards' faults are signals), with mm's default regions for a task
    # (256: no MM_REGIONS here), which the mode's 5 000 threads would run
    # out of at about the hundredth if a stack were never unmapped.
    # stacksmain: the same image alone again ("glibctest stacksmain": the
    # first thread ends by pthread_exit and is joined).
    stacks|stacksmain) kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=20480u"; root=glibcroot
        mods="$gmods stubfs fsarchive execstub procstub"
        uextra="-DGT_FS -DGT_PROC -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=16384u -DGT_MM_TABLES=80u"
        mmflags="-DMM_MAX_TASKS=4u -DMM_TASK_PAGES=16384u -DMM_PAGES=16384u"; ubuild=build/$n; tmo=1500
        ksizes=$big
        [ -n "${STUBFS:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (STUBFS or GLIBCTEST unset: tools/phase7/stubs.sh)"; return; }
        xmake="GLIBC_MODE=$n STUBS=$STUBFS" ;;
    # Phase 7 step 6: fork, wait and SIGCHLD (the plan's design of step 6,
    # item 7) under glibctest's "fork" mode (user/glibctest/fork.c): the
    # stacks runs' arrangement (stubfs and procstub, a process port), with
    # 48 task records in mm (the most its slots allow) and the program's tree
    # 36 of them (GT_TREE_TASKS; mm's default is half: "forkfill" sets 12,
    # where "fork with mm out of tasks" stops), a child's
    # quota of 128 (MM_CHILD_QUOTA: its leaves, 16 futex
    # buckets, its threads' notifications, its signal and fault threads and
    # their contexts, its own children's threads and contexts), the root's
    # loader's log of pages (LD_LOG) for mm's 48 table runs, the
    # kernel's threads 256 (a child has three) and its badge accounts 1024
    # (the default since step 7, over all tasks: a glibc child mints its receive
    # rights' send capabilities again, and the seventh live child found
    # the table full). The program's pages are mm's from its start, so
    # that a clone copies them: glibcroot starts it through execstub (step
    # 7, the design's item 8; GT_MM_IMAGE and its stage did it before).
    # forkanon: MAP_SHARED anonymous memory across a fork, which
    # mm keeps private (findings: it fails). forkbench1 and forkbench64: the
    # measurement (item 8), a pool for a parent of 64 MiB and its tree's
    # ceiling (half the pool): the pool comes from one root frame (two of
    # 81920 pages, a VM of 1 GiB); mm's own tables 320 pages (the pool's
    # map alone takes 256); mm's tasks 16 and a tree of 12 (one child at a
    # time; with 48 tasks of 32768 pages mm's image needs more tables than
    # the loader's LD_TABLE_PAGES). The others: mm's pool
    # 32768 pages, the tree's ceiling half of it, in a VM of 512 MiB: each
    # child costs its tree about 390 pages at its clone once the parent
    # has a window region (mm copies the parent's kernel regions; findings
    # 2026-12-16): with 16384 the ceiling came at 17 children. The fork
    # runs' "fork with mm out of pages" then stops at 32 children, at mm's
    # pages for page tables (each child takes a run of 16 for its kernel
    # regions' maps, of mm's 64: HOST_TABLE_SHARED; findings 2026-12-17),
    # before the tree's 36 tasks or its pages' ceiling.
    # Phase 7 step 7: "exec" (user/glibctest/exec.c): the forkfill image, a
    # tree of 12 tasks ("execve with mm out of tasks" counts 11 children);
    # "execbench" its measurement.
    # p7-exec3: "execlimits" (exec.c's limits_mode): stubfs's limits for
    # file_exec_paths, with execstub-slow as the exec server
    # (EXECSTUB_ELF); the fork image (a tree of 36 tasks: 9 children and
    # their new tasks at once).
    # Phase 7 step 8: "recover" (user/glibctest/recover.c): the exec image
    # (the mode forks, and runs itself once more).
    fork|forkanon|forkfill|forkbench1|forkbench64|exec|execbench|execlimits|recover) kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=40960u"; root=glibcroot; mem=512M
        mods="$gmods stubfs fsarchive execstub procstub"
        uextra="-DGT_FS -DGT_PROC -DGT_TREE_TASKS=36u -DLD_LOG=8192u -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=32768u -DGT_MM_TABLES=160u"
        mmflags="-DMM_MAX_TASKS=48u -DMM_TASK_PAGES=16384u -DMM_PAGES=32768u -DMM_CHILD_QUOTA=128u"; ubuild=build/$n; tmo=1500
        ksizes="-DJOIST_MAX_OBJECTS=8192u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=256u -DJOIST_MAX_LEAVES=512u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u -DROOT_BUDGET=16384u"
        case $n in forkfill|exec|execbench|recover)
            uextra="-DGT_FS -DGT_PROC -DGT_TREE_TASKS=12u -DLD_LOG=8192u -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=32768u -DGT_MM_TABLES=160u" ;;
        forkbench*)
            kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=81920u"; mem=1024M
            uextra="-DGT_FS -DGT_PROC -DGT_TREE_TASKS=12u -DLD_LOG=8192u -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=65536u -DGT_MM_TABLES=320u"
            mmflags="-DMM_MAX_TASKS=16u -DMM_TASK_PAGES=32768u -DMM_PAGES=65536u -DMM_CHILD_QUOTA=128u" ;;
        esac
        [ -n "${STUBFS:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (STUBFS or GLIBCTEST unset: tools/phase7/stubs.sh)"; return; }
        xmake="GLIBC_MODE=$n STUBS=$STUBFS"
        [ "$n" != execlimits ] || xmake="$xmake EXECSTUB_ELF=execstub-slow" ;;
    # Phase 7 step 9: the exit program (user/exitprog; the plan's design
    # of step 9), the archive's /bin/exitprog ($STUBFS/exitprog.elf, which
    # tools/phase7/stubs.sh builds with the stubs), started by glibcroot
    # (GT_EXITPROG) through execstub with stubfs and procstub: the fork
    # runs' image (the program has 16 children at once). Its transcript,
    # the lines of the serial log between the root's "started" and "the
    # program ended" that begin with one of its topics, must be Linux's
    # (xscript), line for line. exitprog-j4: "exitprog -j 4", four copies
    # at once (EXITPROG_JOBS), each with 4 children at once: 16 in all, as
    # the plain run has (mm's 48 tasks hold them).
    exitprog|exitprog-j4) kextra="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=40960u"; root=glibcroot; mem=512M
        mods="$gmods stubfs fsarchive execstub procstub"
        uextra="-DGT_FS -DGT_PROC -DGT_EXITPROG -DGT_TREE_TASKS=36u -DLD_LOG=8192u -DGT_WAIT_NS=1200000000000ull -DGT_POOL_PAGES=32768u -DGT_MM_TABLES=160u"
        mmflags="-DMM_MAX_TASKS=48u -DMM_TASK_PAGES=16384u -DMM_PAGES=32768u -DMM_CHILD_QUOTA=128u"; ubuild=build/$n; tmo=1500
        ksizes="-DJOIST_MAX_OBJECTS=8192u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=256u -DJOIST_MAX_LEAVES=512u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u -DROOT_BUDGET=16384u"
        [ -n "${STUBFS:-}" ] && [ -n "${GLIBCTEST:-}" ] ||
            { echo "selftest $full: SKIPPED (STUBFS or GLIBCTEST unset: tools/phase7/stubs.sh)"; return; }
        xmake="GLIBC_MODE=exitprog STUBS=$STUBFS EXITPROG=$STUBFS/exitprog.elf"; xscript=../user/exitprog/exitprog.linux.txt
        [ "$n" != exitprog-j4 ] || { xmake="$xmake EXITPROG_JOBS=4"; xscript=../user/exitprog/exitprog-j4.linux.txt; } ;;
    [0-9]*) kextra="-DJOIST_SELFTEST=$n"; root=hello ;;
    ubsan-[0-9]*) kextra="$ub -DJOIST_SELFTEST=${n#ubsan-}"; root=hello ;;
    ubsan-*) kextra="$ub"; root=${n#ubsan-} ;;
    *) kextra=""; root=$n ;;
    esac
    case $full in chk-*) kextra="$kextra $chk" ;; esac
    # The checking kernel checks every invariant on every exit: a tenth of
    # the IPC-buffer round trips, or it outlives the time limit on a busy
    # build VM (it did, 2026-10-15, at the full run of step 10).
    case $full in chk-*pingpong-buf)
        uextra="-DPING_WORDS=512u -DPING_ROUNDS=2000u"; ubuild=build/buf-chk ;;
    esac
    # ... and pageroot's waits ten times longer there (its eviction test ran
    # past a minute on it, 2026-11-26).
    case $full in chk-*pageroot)
        uextra="-DMMC_FILES -DPAGE_WAIT_ROUNDS=120000u"; ubuild=build/pageroot-chk; tmo=2400 ;;
    esac
    # ... and the test translator's client a longer wait there too.
    case $full in chk-*pagertr)
        uextra="$uextra -DGT_PAGER_WAIT_NS=1800000000000ull"; ubuild=build/pagertr-chk; tmo=2400 ;;
    esac
    n=$full
    case $cpu in *enable-kvm*)
        [ -w /dev/kvm ] || { echo "selftest $n: SKIPPED (no /dev/kvm here; it needs the real CPU)"; return; } ;;
    esac
    # shellcheck disable=SC2086
    make -s BUILD=$b KEXTRA="$kextra" ROOT_TASK=$root MODULES="$mods" UEXTRA="$uextra" \
        USER_BUILD=$ubuild ${ksizes:+KSIZES="$ksizes"} ${mmflags:+MMFLAGS="$mmflags"} $xmake $b/joist.iso >/dev/null 2>&1 ||
        { echo "selftest $n: BUILD FAILED"; fail=1; return; }
    boot $b/joist.iso $log
    st=$?
    ok=1
    [ "$st" -eq "$want" ] || ok=0
    for p in "$@"; do grep -a -q -- "$p" $log || ok=0; done
    # The exit program's transcript against Linux's, line for line.
    if [ -n "$xscript" ]; then
        tr -d '\r' < $log | sed -n '/^glibcroot: started$/,/^glibcroot: the program ended$/p' |
            grep -a -E '^(exitprog|files|fork|exec|signals|threads): ' > $log.transcript
        cmp -s $xscript $log.transcript || ok=0
    fi
    if [ $ok -eq 1 ]; then
        echo "selftest $n: ok ($(grep -a -m1 -E 'EXCEPTION|UBSAN|#BP|ping: [0-9]+ round|STACK SMASHED|sched: all ok|fault: all ok|cascade: (all ok|FAILED)|ipcbench: done|smp: (all ok|one CPU)|grow: all ok|faultinj: all ok|revoke: all ok|mm: (all ok|FAILED)|cow: (all ok|FAILED)|glibcroot: (all ok|FAILED)|root task (fault|exited|refused)|refused|sysfuzz: done' $log | tr -d '.' | sed 's/^joist: //'))"
    else
        echo "selftest $n: FAILED (QEMU status $st, wanted $want)"
        [ -z "$xscript" ] || { echo "its transcript against Linux's ($xscript: <):"; diff $xscript $log.transcript | head -60; }
        cat $log; fail=1
    fi
}
run 1 5 "EXCEPTION 6 (#UD invalid opcode)" "rip 0xffffffff8"
run 2 5 "EXCEPTION 14 (#PF page fault)" "cr2 0xffff900000000000"
run 3 1 "#BP breakpoint at 0xffffffff8" "joist: ok"
# Step 4: the kernel's own page tables enforce W^X. Error codes: 0x3 = present
# page, write; 0x11 = present page, instruction fetch.
run 4 5 "EXCEPTION 14 (#PF page fault)" "error 0x0000000000000003"
run 5 5 "EXCEPTION 14 (#PF page fault)" "error 0x0000000000000011"
# Step 6: user mode. Root task exits with 0: status 1; root task fault: 9.
run hello 1 "hello from user mode" "root task exited with code 0"
run badptr 1 "badptr: refused as expected" "root task exited with code 0"
run ud 9 "root task fault: #UD invalid opcode at 0x0000000000400004"
run rowrite 9 "root task fault: #PF page fault at" "address 0x0000000000401000"
run spin 1 "spin: done" "root task exited with code 0"
# Step 7: the system-call fuzzer, default seed, 1 000 000 calls.
run sysfuzz 1 "sysfuzz: done" "registers preserved" "root task exited with code 0"
# The sysret hazard: a syscall in the last two bytes of the user half must be
# refused (status 7: code 3), not sysret to 0x800000000000.
run sysrethole 7 "syscall returning to non-canonical 0x0000800000000000"
# Step 8: the double fault arrives on its own stack (IST1).
run 7 5 "EXCEPTION 8 (#DF double fault)" "on IST stack 1"
# Phase 3's exit: a kernel stack that overflows hits its guard page (the
# fault, with no stack to be taken on, becomes the double fault); and the
# stack protector catches a write past a protected function's array.
run 8 5 "selftest: kernel stack overflow" "EXCEPTION 8 (#DF double fault)" "on IST stack 1"
# Phase 4: the double fault, NMI and machine check each have a stack of their
# own (IST 1, 2, 3), each with a guard page under it: a push into the guard
# faults (and becomes the double fault, on IST 1), and NMI and machine check
# arrive on their own stacks.
run 10 5 "push into the guard under IST stack 1" "EXCEPTION 8 (#DF double fault)" "on IST stack 1"
run 11 5 "push into the guard under IST stack 2" "EXCEPTION 8 (#DF double fault)" "on IST stack 1"
run 12 5 "push into the guard under IST stack 3" "EXCEPTION 8 (#DF double fault)" "on IST stack 1"
run 13 5 "selftest: nmi" "EXCEPTION 2 (NMI)" "on IST stack 2"
run 14 5 "selftest: machine check" "EXCEPTION 18 (#MC machine check)" "on IST stack 3"
run 9 5 "selftest: stack smash" "STACK SMASHED"
# Step 8: the kernel's UBSan build (trap mode): a deliberate signed overflow is
# named, and the normal root task and the fuzzer run clean under it.
run ubsan-6 5 "UBSAN: signed add overflow (kind 0)"
run ubsan-hello 1 "hello from user mode" "root task exited with code 0"
run ubsan-sysfuzz 1 "sysfuzz: done" "registers preserved"
# Phase 3 step 4: three tasks. The root task loads pong and ping from boot
# modules into address spaces of their own and hands them their endpoints;
# ping calls pong 1000 times and reports. The long run is preempted by the
# timer hundreds of times in mid-IPC; the UBSan kernel runs it too.
run pingpong 1 "root: pong and ping started" "ping: 1000 round trips ok" \
    "root: ping reported 1000 round trips" "root task exited with code 0"
run pingpong-long 1 "ping: 200000 round trips ok" "root: ping reported 200000 round trips"
run ubsan-pingpong 1 "ping: 1000 round trips ok" "root task exited with code 0"
# Phase 3 step 5: the scheduler, seen from user mode (user/schedroot): fixed
# priorities and preemption on waking, a budget enforced per period (in user
# mode and in system calls), equals taking turns, a passive server working on
# its client's budget; and (0017's amendment of 2026-12-01) a short sleep
# beside a spinner ending on time, which needs the timer moved sooner.
run sched 1 "sched: priorities ok" "sched: budget ok" "sched: kernel time ok" "sched: equals ok" \
    "sched: sooner ok" "sched: donation ok" "sched: clock ok" "sched: own tls ok" "sched: set tls ok" "sched: stop ok" "sched: fpu ok" "sched: all ok" "root task exited with code 0"
run ubsan-sched 1 "sched: all ok" "root task exited with code 0"
# Phase 3 step 6: fault IPC and thread control, seen from user mode
# (user/faultroot): a fault is a message to the handler, who reads and writes
# the thread's registers and resumes or ends it; a page fault resolved by
# mapping; no handler destroys the task; an unanswered fault leaves the
# thread suspended; suspend, resume, kill, abort, the TLS base.
run fault 1 "fault: resume ok" "fault: pager ok" "fault: terminate ok" \
    "faulted (#DE divide error at 0x00000000004[0-9a-f]*) with no handler: destroyed" \
    "faulted (#UD invalid opcode at 0x00000000004[0-9a-f]*) with no handler: destroyed" \
    "fault: no handler ok" "fault: unresolved ok" "fault: control ok" "fault: all ok" \
    "root task exited with code 0"
run ubsan-fault 1 "fault: all ok" "root task exited with code 0"
# Phase 3 step 7: destroying a chain of tasks with full capability tables
# (user/cascaderoot) doesn't keep a higher priority waiting, and everything
# comes back. On a kernel that sweeps a cascade in one piece the same test
# fails (status 7: the root task exits 1), which shows it can tell.
run cascade 1 "cascade: preemption ok" "cascade: all ok" "root task exited with code 0"
run ubsan-cascade 1 "cascade: all ok" "root task exited with code 0"
run cascade-nopreempt 7 "cascade: FAILED: a higher priority waited for a whole cascade"
# Phase 3 step 8: with PCID (the real CPU, through KVM), where switching
# address spaces no longer flushes the TLB: the fault test (a page unmapped
# from a task that isn't running must fault again), ping-pong, and the
# cascade (spaces destroyed and their numbers reused).
run pcid-fault 1 "address spaces: PCID in use" "fault: pager ok" "fault: all ok"
run pcid-pingpong 1 "address spaces: PCID in use" "ping: 1000 round trips ok"
run pcid-cascade 1 "address spaces: PCID in use" "cascade: all ok"
# Phase 3 step 8: the IPC benchmark runs (four measurements, each in one
# line), and on the real CPU no median is more than 25% above its baseline
# (test/ipcbench.baseline): the regression gate.
run bench 1 "ipcbench: a system call that does nothing: n=" "ipcbench: two address spaces, passive server: n=" \
    "ipcbench: one address space, passive server: n=" "ipcbench: done" "root task exited with code 0"
run bench-gate 1 "address spaces: PCID in use" "ipcbench: done"
if [ -f build/selftest-bench-gate/serial.log ] && [ -w /dev/kvm ]; then
    grep -v '^#' test/ipcbench.baseline | grep '|' | while IFS='|' read -r what base; do
        got=$(grep -a "ipcbench: $what: " build/selftest-bench-gate/serial.log | sed -n 's/.* p50=\([0-9]*\) .*/\1/p')
        if [ -z "$got" ] || [ "$got" -gt $((base + base / 4)) ]; then
            echo "bench gate: FAILED: $what: median ${got:-missing}, baseline $base (limit $((base + base / 4)))"
            echo 1 > build/selftest-bench-gate/failed
        else
            echo "bench gate: ok: $what: median $got cycles (baseline $base)"
        fi
    done
    [ -f build/selftest-bench-gate/failed ] && { rm -f build/selftest-bench-gate/failed; fail=1; }
fi
# Phase 3 step 9: more than one CPU (decision 0016: one kernel lock). The
# multiprocessor test itself, then the tests above again on 2 and 4 CPUs
# (those written for one CPU keep the others busy: user/lib/testroot.h),
# emulated and on the real CPU; and on a kernel that checks the core's
# invariants before every exit to user mode, which is where a race between
# CPUs would show.
run smp 1 "smp: one CPU: nothing to test" "root task exited with code 0"
for ncpu in 2 4; do
    run smp$ncpu-smp 1 "smp: $ncpu CPUs" "smp: parallel ok" "smp: priorities ok" "smp: ipc ok" \
        "smp: control ok" "smp: destroy ok" "smp: all ok"
    run kvm-smp$ncpu-smp 1 "cpus in use: $ncpu" "smp: all ok"
    run smp$ncpu-hello 1 "cpus in use: $ncpu" "hello from user mode" "root task exited with code 0"
    run smp$ncpu-pingpong 1 "ping: 1000 round trips ok" "root: ping reported 1000 round trips"
    run smp$ncpu-sysfuzz 1 "sysfuzz: done" "registers preserved" "root task exited with code 0"
    run smp$ncpu-fault 1 "cpus in use: $ncpu" "fault: all ok"
    run kvm-smp$ncpu-fault 1 "cpus in use: $ncpu" "fault: all ok"
    run smp$ncpu-sched 1 "cpus in use: $ncpu" "sched: all ok"
    run smp$ncpu-cascade 1 "cpus in use: $ncpu" "cascade: all ok"
    run kvm-smp$ncpu-cascade 1 "cpus in use: $ncpu" "cascade: all ok"
done
# (The checking kernel on the real CPU only: emulated, it is too slow for
# the tests' own time limits. And not the tests that measure shares of
# time: the check, at every exit, is time too.)
run chk-kvm-smp4-smp 1 "smp: all ok"
run chk-kvm-smp4-fault 1 "fault: all ok"
run chk-kvm-smp2-pingpong 1 "ping: 1000 round trips ok"
run chk-kvm-smp4-pingpong 1 "ping: 1000 round trips ok"
# Phase 3's exit: the IPC buffer. Ping sends its whole buffer (512 words)
# with every call and gets it back complemented, between two address
# spaces: on one CPU, on 4 real ones, and on the checking kernel.
run pingpong-buf 1 "ping: 20000 round trips ok, 512 words of the IPC buffer each way each time" \
    "root task exited with code 0"
run kvm-smp4-pingpong-buf 1 "ping: 20000 round trips ok, 512 words"
run chk-kvm-smp2-pingpong-buf 1 "ping: 2000 round trips ok, 512 words"
# Phase 3's exit: no kernel memory growth (user/growroot). Rounds of tasks,
# threads, objects, capabilities and mappings made and destroyed, every
# fixed table filled to E_NOMEM, cycles of tasks reaped, children making
# system calls at random; the kernel's counters (debug_counters) must be
# where they were after the first round, every round. On one emulated CPU
# (8 rounds), on 4 real ones (40), and on the checking kernel.
run grow 1 "grow: all ok" "root task exited with code 0"
run kvm-smp4-grow40 1 "cpus in use: 4" "grow: all ok"
run chk-kvm-smp4-grow 1 "grow: all ok"
# Phase 3's exit: fault injection (user/faultinj). Clients and servers
# killed at points chosen from a seed (in a Call, holding a reply
# capability or a saved reply, with a capability on its way, while
# signalling or waiting), and the survivors checked against docs/abi.md:
# E_PEER, E_GONE, no-senders and dead names when it says and once, nothing
# hanging, nothing left. 100 rounds a seed, a seed a run: on one emulated
# CPU, on 2 and 4, on 2 and 4 real ones, and on the checking kernel. The
# kill points a seed reaches are the seed's choice, so each run must reach
# them all.
for t in faultinj-1 faultinj-2 smp2-faultinj-3 smp4-faultinj-4 kvm-smp2-faultinj-5 \
    kvm-smp4-faultinj-6 chk-kvm-smp4-faultinj-7; do
    run $t 1 "faultinj: call ok" "faultinj: server ok" "faultinj: saved ok" "faultinj: transfer ok" \
        "faultinj: signal ok" "faultinj: 13 of 13 kill points covered" "faultinj: all ok" \
        "root task exited with code 0"
done
# Phase 4, decision 0022 (user/revokeroot): the batched capability copy and
# revoke by kill through the ABI: same slots, the mask, what is skipped, a
# stop part way, a batch into a dead task; a killed frame unmapped from two
# spaces and refused everywhere after. Emulated, on the real CPU, and on the
# checking kernel.
run revokeroot 1 "revoke: batch ok" "revoke: kill ok" "revoke: dead task ok" "revoke: all ok" \
    "root task exited with code 0"
run kvm-smp2-revokeroot 1 "revoke: all ok" "root task exited with code 0"
run chk-kvm-smp2-revokeroot 1 "revoke: all ok" "root task exited with code 0"
# Phase 4 step 6, decision 0023 (servers/mm, user/mmroot): the memory
# manager started passive, tasks handed to it, anonymous memory mapped on
# demand, protected and unmapped through it, faults it refuses ending the
# task (Phase 6: passed on, below), and every task forgotten and its pages back once it is destroyed;
# part D2: a fork through mm's CLONE (each side sees only its own writes,
# the child destroyed and forgotten), SHARE only with the target's consent
# and kept across a clone, refused clones undone, a child still pending
# when its parent goes destroyed with it. Phase 5 step 3 (0030): a region
# capability asked of mm, grown, mapped by the client itself, copied by a
# fork, freed, its pages counted by mm throughout. Phase 5 step 4 (0028):
# a fork bomb and two memory hogs, each its own tree, stopped at their
# trees' limits beside a fourth tree that faults and forks, never refused.
# Phase 6 step 3 (0027): mm is each task's pager; the faults it refuses
# (read-only write, outside, guard page) it passes on, and with no
# exception handler the task ends; with one (a thread of the root's) the
# handler gets each with its code, address, access and pc, rewrites the
# thread's registers and resumes it ("passed"); and a handler that keeps a
# passed fault for ever doesn't stop mm serving a fork's demand-zero and
# copy-on-write faults and a basic client ("hung handler"). On 1, 2 and 4
# CPUs, emulated and on the real CPU, and on the checking kernel.
# Phase 7 step 7 ("build"): a child made empty (MM_REQ_TASK_NEW) and built
# from pages through its builder, every refusal checked, kept and run with a
# leaf grown in its table by its parent (0036); others cancelled, killed and
# orphaned, no builder outliving its child; the root's own builder.
run mmroot 1 "mm: started, passive ok" "mm: basic ok" "mm: read-only write ok" "mm: outside ok" "mm: guard page ok" \
    "mm: passed ok" "mm: hung handler ok" \
    "mm: fork ok" "mm: share ok" "mm: clones undone ok" "mm: orphans ok" "mm: quota ok" "mm: region ok" \
    "mm: build ok" "mm: trees ok" "mm: a pending task goes with its maker at once ok" "mm: all ok" "root task exited with code 0"
for t in smp2-mmroot smp4-mmroot kvm-smp1-mmroot kvm-smp2-mmroot kvm-smp4-mmroot chk-kvm-smp2-mmroot; do
    run $t 1 "mm: passed ok" "mm: hung handler ok" "mm: build ok" "mm: all ok" "root task exited with code 0"
done
# 0023's amendment of 2026-12-25 (mmroot-gone): mm collects a task when it
# dies. A client killed while a pending task it made holds a capability to
# an endpoint of the root's with a no-senders binding: the root, sending mm
# nothing, gets the notification within its time limit (before the
# amendment, never: mm collected at its next message). And the cost's
# bound: a tree that clones and kills as fast as it can leaves a task of
# another tree at a lower priority its progress.
# (mmroot-killloop compares rates: not on the checking kernel.)
for t in mmroot-gone smp2-mmroot-gone smp4-mmroot-gone kvm-smp1-mmroot-gone kvm-smp2-mmroot-gone kvm-smp4-mmroot-gone chk-kvm-smp2-mmroot-gone; do
    run $t 1 "mm: started, passive ok" "mm: a pending task goes with its maker at once ok" "mm: all ok" "root task exited with code 0"
done
for t in mmroot-killloop smp2-mmroot-killloop smp4-mmroot-killloop kvm-smp1-mmroot-killloop kvm-smp2-mmroot-killloop kvm-smp4-mmroot-killloop; do
    run $t 1 "mm: started, passive ok" "mm: kill loop ok" "mm: all ok" "root task exited with code 0"
done
# Phase 7 step 6, item 2: a fork of file mappings. Parent and child write
# MAP_SHARED pages and each sees the other's, MAP_PRIVATE ones and neither
# does; the child's msync, the pager's flush, an eviction and a truncation
# reach both; a clone cancelled; the child's end, and the parent's, with the
# other's mappings going on. (0035: a task's identity through the ABI.)
# Step 7 ("build from files"): a child built with its text and its data
# mapped from a pager's files, run; one cancelled while a request on its
# builder waits for a hung pager.
run mmroot-files 1 "mm: started, passive ok" "mm: fork of file mappings ok" "mm: build from files ok" "mm: basic ok" "mm: all ok" "root task exited with code 0"
for t in smp2-mmroot-files smp4-mmroot-files kvm-smp1-mmroot-files kvm-smp2-mmroot-files kvm-smp4-mmroot-files chk-kvm-smp2-mmroot-files; do
    run $t 1 "mm: fork of file mappings ok" "mm: build from files ok" "mm: all ok" "root task exited with code 0"
done
# Phase 6 step 6 (0033; user/pageroot, user/pagerd): mm's file pages on
# the real kernel, its helpers calling synthetic pagers. Private and shared
# mappings, several threads on the same and different pages, writes,
# msync, checked at the pager and through a second mapping, a private
# mapping's write reaching neither; a pager whose reads of one file say
# MM_PGR_WRITABLE (libpager's write_lock, Phase 6 step 7): its shared writes
# with no PG_UNLOCK, another file's still asking, its pages evicted and read
# again so; an injected error, a file's end, the
# pager's PG_SIZE, PG_SYNC and PG_FLUSH; files larger than mm's pool read
# and written at once, a slow pager among them (eviction); a pager whose
# page-in faults on another of its own files through its own mapping
# (ext2fs's shape) finishing; a hung pager while the other's files are
# served, then killed (its client's faults SIGBUS/BUS_OBJERR); a pager
# killed mid-run (cached pages still served); one dying by itself mid-run;
# one killed while mm has nothing else to do, its death still reaching mm
# (its watcher, 0033's amendment of 2026-12-01).
# Only mm may page (0033's amendment of 2026-11-29): a client's own
# PG_READ and PG_WRITE through its pager capability, read-only and
# writable, refused, the page unchanged; its PG_HELLO with a capability to
# mm badged for its task refused, mm's own kept.
# On 1, 2 and 4 CPUs, emulated and on the real CPU, and on the checking
# kernel.
run pageroot 1 "page: started, passive ok" "page: pagers started ok" \
    "page: a client's PG_READ, PG_WRITE and PG_HELLO refused (read-only capability) ok" "page: private read ok" \
    "page: a client's PG_READ, PG_WRITE and PG_HELLO refused (writable capability) ok" \
    "page: shared write and msync ok" "page: write_lock ok" "page: injected errors, a file's end, PG_SIZE, PG_SYNC and PG_FLUSH ok" \
    "page: eviction under load ok" "page: recursive pager ok" "page: hung pager ok" \
    "page: hung pager killed: its client's faults passed BUS_OBJERR ok" "page: killed pager ok" \
    "page: pager died mid-run ok" "page: quiet death ok" "page: all ok" "root task exited with code 0"
for t in smp2-pageroot smp4-pageroot kvm-smp1-pageroot kvm-smp2-pageroot kvm-smp4-pageroot chk-kvm-smp2-pageroot; do
    run $t 1 "page: a client's PG_READ, PG_WRITE and PG_HELLO refused (read-only capability) ok" \
        "page: a client's PG_READ, PG_WRITE and PG_HELLO refused (writable capability) ok" \
        "page: write_lock ok" "page: eviction under load ok" "page: recursive pager ok" "page: hung pager ok" "page: killed pager ok" \
        "page: pager died mid-run ok" "page: quiet death ok" "page: all ok" "root task exited with code 0"
done
# Phase 4's exit (docs/phase4-plan.md, *Testing*): cowstress, fork trees
# 4-6 deep through mm, two writers a task on the same pages, tasks killed
# mid-fault and mid-fork, every page verified after every step, the
# kernel's counters level after every round. One CPU emulated, 2 and 4 on
# the real CPU, and the checking kernel. Phase 5 step 3 (0030): some tasks
# hold a region, grown through mm and mapped by the task, written and
# verified with the rest, copied by a fork; tasks killed mid-request.
run cow3 1 "cow: mm full, refused ok" "cow: round 2 ok" "cow: all ok" "root task exited with code 0"
run kvm-smp1-cowstress 1 "cow: cpus 1" "cow: all ok" "root task exited with code 0"
run kvm-smp2-cowstress 1 "cow: cpus 2" "cow: all ok" "root task exited with code 0"
run kvm-smp4-cowstress 1 "cow: cpus 4" "cow: all ok" "root task exited with code 0"
run chk-kvm-smp2-cow3 1 "cow: all ok" "root task exited with code 0"
# Phase 5 step 7: glibc on Joist (user/glibctest, started by
# user/glibcroot as the Hurd's exec server would): start-up, malloc over
# mm, stdio, the clock and sleeps, fork refused, TLS, pthreads (htl on
# Joist's threads and the futex queues), stdout on the root's console, and
# exit with its status; mm forgets the task. 1, 2 and 4 real CPUs.
# Phase 5 step 9: a read of 200 KiB at once, through the write window, a
# slice of libc's window region (decision 0032), which vm_deallocate and
# vm_protect refuse.
run glibc 1 "glibc: main reached" "glibc: malloc ok" "glibc: malloc in a region ok" "glibc: nanosleep ok" "glibc: fork refused ok" \
    "glibc: getcwd with no root directory: 300 failures, each EIO, the heap in use as it was ok" \
    "glibc: printf through the console" "glibc: a write past 4 KiB, whole ok" "glibc: a long write ok" "glibc: a long read ok" \
    "glibc: window region held ok" "glibc: stdin at its end ok" \
    "glibc: pthread_join ok" "glibc: mutex ok" "glibc: pid ok" "glibc: robust mutex excludes ok" \
    "glibc: a thread's write ok" "glibc: all ok" "glibcroot: exit status 0, code 0" \
    "glibcroot: all ok" "root task exited with code 0"
run kvm-smp1-glibc 1 "glibc: a long read ok" "glibc: getcwd with no root directory: 300 failures, each EIO, the heap in use as it was ok" "glibc: all ok" "glibcroot: exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
run kvm-smp2-glibc 1 "glibc: a long read ok" "glibc: all ok" "glibcroot: exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
run kvm-smp4-glibc 1 "glibc: a long read ok" "glibc: all ok" "glibcroot: exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
run kvm-smp1-glibc-clockstop 1 "glibc: nanosleep ok" "glibc: a long read ok" "glibc: all ok" "glibcroot: all ok" "root task exited with code 0"
run kvm-smp2-glibc-clockstop 1 "glibc: nanosleep ok" "glibc: a long read ok" "glibc: all ok" "glibcroot: all ok" "root task exited with code 0"
# Phase 7 step 3: Joist's glibc locks as critical sections (a thread
# suspended in the names lock is deferred, the mark fires as it lets go; a
# "handler" making RPCs never deadlocks), a blocked RPC interrupted
# (interrupt_operation answered by a slow server of the test's) and aborted
# when the server doesn't answer, a lock's futex wait going on after an
# abort, sem_wait and clock_nanosleep returning EINTR. 1, 2 and 4 CPUs,
# emulated and under KVM.
abort_ok="abort: names lock: found in a critical section, marked ok"
abort_ok2="abort: names lock: the mark fired as it let go ok"
abort_ok3="abort: handler rpc: never a deadlock, the thread goes on ok"
abort_ok4="abort: slow server: the answer through interrupt_operation ok"
abort_ok5="abort: no answer: EINTR by the abort after the timeout ok"
abort_ok6="abort: no answer: the late reply_write lands nowhere ok"
abort_ok7="abort: futex: a lock's wait goes on after an abort ok"
abort_ok8="abort: clock_nanosleep: EINTR with the time left ok"
# Phase 7 step 3, part 2 (a suspend that doesn't abort): the client
# suspended in its RPC keeps its Call and gets the whole answer; glibc's
# own __joist_thread_interrupt (above's 4 and 5); no RPC of the handler
# test's loop ended by a suspend; interrupt_operation's waittime; Calls to
# mm inside critical sections never fail when the thread is stopped in
# them (found there at least once on 2 and 4 CPUs).
abort_ok9="abort: slow server: suspended without losing the Call, the answer delivered meanwhile ok"
abort_ok10="abort: handler rpc: no RPC ended by a suspend ok"
abort_ok11="abort: waittime: a timed RPC ends when its time is up ok"
abort_ok12="abort: mm: every Call to mm inside a critical section completes ok"
abort_ok13="abort: mm: a thread found stopped in mm's Call, in a critical section ok"
for c in glibc-abort smp2-glibc-abort smp4-glibc-abort kvm-smp1-glibc-abort kvm-smp2-glibc-abort kvm-smp4-glibc-abort; do
    run $c 1 "$abort_ok" "$abort_ok2" "$abort_ok3" "$abort_ok4" "$abort_ok5" "$abort_ok6" "$abort_ok7" "$abort_ok8" \
        "$abort_ok9" "$abort_ok10" "$abort_ok11" "$abort_ok12" "$abort_ok13" \
        "abort: sem_wait: EINTR after an abort ok" "abort: all ok" "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" "root task exited with code 0"
done
# Phase 5 step 10: the Hurd's trans/hello (unchanged but for io.defs' new
# reply word, Phase 7 step 8: tools/phase5/hurd-patches/source), on
# libtrivfs, libports and glibc: started, attached (fsys_startup), its root
# node taken (fsys_getroot), read (each reply's file pointer as io_seek
# says it), sought, stat'ed, a write refused, then killed while a call
# waits in it; the root left clean. 1, 2 and 4 CPUs, emulated and under
# KVM.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}trivfs 1 "hello: fsys_startup ok" "hello: fsys_getroot ok" "hello: io_read ok" \
        "hello: io_seek ok" "hello: io_read's reply reports the file pointer (5 and 14, as io_seek) ok" "hello: io_stat ok" "hello: io_write refused ok" \
        "hello: killed mid-request ok" "glibcroot: all ok" "root task exited with code 0"
done
# Phase 6 step 8: libpager's test translator (user/pagertr) on libtrivfs,
# libpager, libports and glibc, its client a second glibc program mapping
# the file through mmap: private and shared, a second mapping, io_read
# through the translator, msync, a shared write through the read-only
# capability refused, past the end BUS_ADRERR, an injected error
# BUS_OBJERR, pager_sync/return/flush, a truncation, the translator killed
# mid-run (cached pages served, the rest BUS_OBJERR); read-write mappings,
# shared and private, of the file opened read-write (Joist's mmap.c); the
# client's own PG_READ and PG_WRITE through either capability and a forged
# PG_HELLO refused, the file unchanged (0033's amendment of 2026-11-29). 1, 2 and 4 CPUs,
# emulated and under KVM, and the checking kernel.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4- chk-kvm-smp2-; do
    run ${cpus}pagertr 1 "pagertr: fsys_getroot read-write and read-only ok" \
        "pagertest: shared writes seen by a second mapping at once ok" \
        "pagertest: after msync the translator has them (pager_write_page) ok" \
        "pagertest: mmap MAP_SHARED write of the read-only file: EACCES ok" \
        "pagertest: msync: the translator has them ok" \
        "pagertest: msync of it: nothing reaches the translator ok" \
        "pagertest: a PG_READ and a PG_WRITE this client sent through the read-only capability refused, the file unchanged ok" \
        "pagertest: a PG_READ and a PG_WRITE this client sent through the writable capability refused, the file unchanged ok" \
        "pagertest: a forged PG_HELLO refused (a capability to mm badged for a task; a pager capability) ok" \
        "pagertest: mm's own capability to the translator kept: a page it hadn't read served after ok" \
        "pagertest: past the file's end: BUS_ADRERR (its last page served) ok" \
        "pagertest: pager_read_page's error: BUS_OBJERR ok" \
        "pagertest: pages past the new end: BUS_ADRERR, though mm had them ok" \
        "pagertest: the descriptors' recovery records: inherited across exec; the file pointer the preads' replies reported, 0 ok" \
        "pagertest: io_read's replies report the file pointer (as lseek, and in the record); a pread leaves it ok" \
        "pagertest: io_write's replies report the file pointer (as lseek, and in the record); a pwrite leaves it ok" \
        "pagertest: pages mm has still served after the kill (a second mapping) ok" \
        "pagertest: pages it hadn't: BUS_OBJERR ok" \
        "pagertest: io_read of the dead translator fails: EIO ok" \
        "pagertest: its record: gone, with the last offset reported ok" "pagertest: all ok" \
        "pagertr: the client's exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
done
# Phase 7 step 4: the stub filesystem (user/stubfs; decision 0034) and
# glibc's file calls against it (user/glibctest/files.c): the archive's
# files read and not written (EACCES), files and directories made, written,
# read back, renamed and removed, the errors, a file of more than 8 MiB
# read in one read (fd-read.c's loop), mmap private and shared with msync
# (io_map through libpager), ENOSPC at the pool's 4 MiB, the six routines
# the owner added to the design's list (statfs, fsync, futimens,
# file_check_access, FIONREAD, tmpfile), the routines stubfs doesn't serve
# refused, and a second client destroyed in the
# middle of its requests while the first is served. Step 4, part 2 (one
# name per port, glibc's joist-names.c): a right sent to the program's own
# server thread twice is one name, a receive right's own port arriving
# takes its name, insert_right under another name KERN_RIGHT_EXISTS, two
# identity ports of one file one name, getcwd three ways (and ERANGE at the
# root for a size of 1; 300 failing calls off the root leaking no port
# name, reference or heap: sysdeps/joist/getcwd.c), dir_rename with
# stubfs finding its own port by its name. 1, 2 and 4 CPUs,
# emulated and under KVM. Skipped where STUBFS (tools/phase7/stubs.sh's
# output directory) or GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}stubfs 1 "glibcroot: stubfs started, its root directory given (no process port)" \
        "files: process: no process port; the pid is the bootstrap port's ok" \
        "files: victim: both clients served, turn and turn about ok" \
        "glibcroot: the second client destroyed at the program's asking, inside a request (its Call received, not yet answered)" \
        "files: victim: destroyed inside a request (its Call received, not yet answered) ok" \
        "files: victim: stubfs serves on (a read, a file made, written, read, removed) ok" \
        "files: archive: EACCES for an open to write, truncate or append to one of its files ok" \
        "files: archive: getcwd in one of its directories ok" \
        "files: identity: two opens of a file have one identity port, one name with two references, and number (st_ino) ok" \
        "files: identity: another file's is another; the filesystem's is one name; neither is an open's port ok" \
        "files: names: a send right sent to oneself twice is one name with two references more ok" \
        "files: names: a receive right's own port arriving gets the receive right's name, a send reference each time ok" \
        "files: names: a server's own port in its request: its receive right's name ok" \
        "files: names: insert_right of a port under another name KERN_RIGHT_EXISTS; under its own, one more reference ok" \
        "files: names: getcwd at the root ok" "files: names: getcwd in a directory (/data/sub) ok" \
        "files: names: getcwd at the root with a size of 1 ERANGE (no buffer, and a buffer: nothing written before it); with 2 it fits ok" \
        "files: names: 300 failing getcwd (NULL, n) off the root, each ERANGE, leave the port names and their references as they were ok" \
        "files: names: and the heap in use as it was (the array given back each time) ok" \
        "files: names: 300 getcwd walks whose directory's io_identity fails (a null port), each EIO, leave the port names, their references and the heap in use as they were ok" \
        "files: names: getcwd after chdir (to .., to a directory made, back to the root) ok" \
        "files: names: dir_rename into another directory and into the root (stubfs finds its own port by its name) ok" \
        "files: writable: 50 000 bytes in one write, the whole count ok" \
        "files: directories: readdir moves the atime, but not with O_NOATIME ok" \
        "files: directories: files and a directory made in it, all read back ok" \
        "files: directories: rename, and onto another file ok" \
        "files: errors: ENOTEMPTY ok" "files: errors: .. never leaves the root ok" \
        "files: mmap: the archive's file private: every byte, zeros after its end in the last page ok" \
        "files: mmap: written through the shared mapping and msync'ed: read sees it (pager_write_page), the size unchanged ok" \
        "files: added: statfs (file_statfs): the pool but the one page in use ok" \
        "files: added: fsync and fdatasync (file_sync), futimens (file_utimens) ok" \
        "files: added: file_check_access: the mode bits, and the read-only part not writable ok" \
        "files: added: FIONREAD (io_readable): what is left from the file pointer; EBADF on an open not for reading ok" \
        "files: added: tmpfile (dir_mkfile): a file with no name ok" \
        "files: unserved: the first stubfs's eight other routines, each MIG_BAD_ID ok" \
        "files: pool: writes until ENOSPC, every page of the 4 MiB pool used ok" \
        "files: opens: at once until ENFILE, the last one still served ok" \
        "files: big: more than 8 MiB in one read, the whole file (fd-read.c's loop) ok" \
        "files: all ok" "glibcroot: exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
done
# The same against the stubfs built with STUBFS_EXTRA (the first stubfs's
# 8 other routines served too): "filesextra".
for cpus in "" kvm-smp2-; do
    run ${cpus}stubfs-extra 1 "files: extra: dir_link (the file's port an argument), and the file lives on under its other name ok" \
        "files: names: getcwd after chdir (to .., to a directory made, back to the root) ok" \
        "files: names: dir_rename into another directory and into the root (stubfs finds its own port by its name) ok" \
        "files: extra: syncfs (file_syncfs), FIONBIO (io_set_some_openmodes, io_clear_some_openmodes) ok" \
        "files: extra: io_restrict_auth (the same file), io_server_version ok" \
        "files: added: statfs (file_statfs): the pool but the one page in use ok" \
        "files: added: tmpfile (dir_mkfile): a file with no name ok" \
        "files: all ok" "glibcroot: exit status 0, code 0" "glibcroot: all ok" "root task exited with code 0"
done
# Phase 7 step 5: signals (glibctest's "signals" mode, user/glibctest/
# signals.c): the Hurd's signal machinery on Joist (glibc's
# sysdeps/joist/hurdsig.c, trampoline.c, sigreturn.c and the rest) with
# procstub (decision 0034) under it. The program has a process port, so
# its signal thread runs: raise, kill of itself and of its process group
# through procstub, sigaction's flags, the masks, sigsuspend and the
# sigwait family, the alternate stack, pthread_kill to a thread in a futex
# wait, a sleep and an RPC, SA_RESTART and EINTR across a slow server's RPC,
# a handler that writes to a file while the signalled thread is inside a
# Joist critical section, the races (400 signals to a thread making port
# and file calls; 200 to one that holds htl's cancel_lock much of the time,
# which the handler's own write takes; 300 to the process while 50 threads start, are signalled
# and end), real faults with their codes and addresses, faults a program
# recovers from by a signal preemptor (pager_memcpy's case), the timers,
# the FPU and SSE registers across a handler, the message port's and
# procstub's checks of their arguments, signals to and from a second
# process (step 6: no longer EPERM), SIGSTOP and SIGCONT with it, and
# default actions (the second process ends by SIGSEGV, the
# program by SIGTERM: "exit status 15"). 1, 2 and 4 CPUs, emulated and
# under KVM. Skipped where STUBFS or GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}signals 1 \
        "glibcroot: stubfs and procstub started, their ports given" \
        "signals: a process port: a message port, the pid procstub's ok" \
        "signals: signals to the process while the itimer thread starts: setitimer returns, the signals are taken, and one more after ok" \
        "signals: raise: the handler ran before raise returned, on the raising thread ok" \
        "signals: raise again: signal's handler stays installed ok" \
        "signals: kill of itself (the message port from procstub): SA_SIGINFO's handler ran before kill returned, si_signo, si_code SI_USER ok" \
        "signals: the signal itself is blocked inside its handler, another isn't ok" \
        "signals: and not after it ok" \
        "signals: kill of itself: si_pid is the sender's process ID (its own), si_code SI_USER ok" \
        "signals: the sender kept while the signal is pending, and given by sigwaitinfo (pending) and sigtimedwait (waited for) ok" \
        "signals: SIGCHLD sent by kill: si_pid the sender, si_code SI_USER ok" \
        "signals: a preemptor for code 0 (SI_USER) alone takes a kill's signal: the sender is the siginfo's alone ok" \
        "signals: raise and pthread_kill name no sender: si_pid -1 ok" \
        "signals: kill of its process group (proc_getpgrppids) reaches it ok" \
        "signals: kill with signal 0: 0; of a pid nobody has: ESRCH ok" \
        "signals: kill with a signal number out of range: EINVAL ok" \
        "signals: sigaction: the old action; SA_NODEFER leaves the signal unblocked in its handler, sa_mask's is blocked ok" \
        "signals: sa_mask's signal is unblocked after the handler ok" \
        "signals: SA_RESETHAND: the action is the default after one delivery ok" \
        "signals: SIG_IGN: raise and kill do nothing ok" \
        "signals: default actions that ignore (SIGCHLD, SIGWINCH, SIGURG): the program goes on ok" \
        "signals: SIGKILL and SIGSTOP are neither caught nor blocked ok" \
        "signals: a handler raises another signal: its handler runs inside the first ok" \
        "signals: sigprocmask: a blocked signal is pending, not delivered ok" \
        "signals: unblocked: delivered (once) before sigprocmask returned ok" \
        "signals: and no longer pending ok" \
        "signals: two of a blocked signal sent to the process: pending, then delivered once at the unblocking ok" \
        "signals: one sent to the thread and one to the process, blocked: both delivered before the unblocking returned ok" \
        "signals: raise of a signal blocked by the raising thread, another thread in pause: pending for it alone, its own handler at the unblocking ok" \
        "signals: the same with a thread ended and not joined, and the pausing thread only just made ok" \
        "signals: pthread_sigmask: blocked, then SIG_SETMASK delivers ok" \
        "signals: sigsuspend: waits for another thread's kill, the handler runs, EINTR, the mask is the old one after ok" \
        "signals: sigsuspend with a signal pending: delivered at once ok" \
        "signals: sigwaitinfo: the signal taken, its handler not run ok" \
        "signals: sigwait of a pending signal ok" \
        "signals: sigtimedwait: no signal, EAGAIN after its time ok" \
        "signals: after the timeout a blocked signal is still blocked and stays pending ok" \
        "signals: sigtimedwait with no time takes the pending one ok" \
        "signals: sigtimedwait with a timeout of 2^63-1 s and of 18446744073 s: waits for the signal sent 60 ms later, no EAGAIN at once ok" \
        "signals: sigtimedwait with tv_nsec of 1000000000, of -1, and tv_sec of -1: EINVAL, at once ok" \
        "signals: pause: ended by pthread_kill's signal, EINTR ok" \
        "signals: sigaltstack and SA_ONSTACK: the handler ran on the alternate stack ok" \
        "signals: pthread_kill to a thread in sem_wait: the handler runs on it while it waits (sem_wait: EINTR, or it waits on) ok" \
        "signals: pthread_kill to a thread in pthread_mutex_lock: the handler runs, the lock is taken only when free ok" \
        "signals: pthread_kill to a thread in nanosleep: the handler runs, EINTR, the time left given ok" \
        "signals: pthread_kill to a thread in an RPC that can't be interrupted: its answer whole, the handler run by the time it returns ok" \
        "signals: an interruptible RPC, no SA_RESTART: interrupt_operation to the server, EINTR, the handler run ok" \
        "signals: an interruptible RPC, SA_RESTART: interrupted, the handler run, sent again (the server saw it twice), its answer whole ok" \
        "signals: an interruptible RPC to a server deaf to interrupt_operation: aborted after the timeout, EINTR, the handler run ok" \
        "signals: a signal to a thread in a Joist critical section (the names lock's): its handler (which writes to a file) waits for its end, and has run when the leaving returns ok" \
        "signals: 400 signals to a thread making port and file calls: every handler ran and wrote, no call of either failed ok" \
        "signals: 200 signals to a thread in and out of htl's cancel_lock (cancellation points), the handler a cancellation point itself (pwrite): every handler ran, none waits for the lock its thread holds ok" \
        "signals: 400 signals to a thread in and out of a Hurd critical section: every handler ran, none inside a section ok" \
        "signals: a thread marked in a critical section, then waiting 150 ms for a Joist lock another thread holds: blocked in its wait (sampled), the handler run when it is out ok" \
        "signals: a thread marked while it waits for a Joist lock, then woken with the lock still held: blocked in its wait again (sampled), the handler run when it is out ok" \
        "signals: the same as the first with the lock's holder at a lower priority: the holder runs, the waiter has the lock when it is let go ok" \
        "signals: 300 signals to the process while two threads make and join threads: each handled, on the one thread that has it unblocked ok" \
        "signals: pthread_kill to each of the 50 threads made meanwhile, as it starts: its handler ran on it, once, before it ended ok" \
        "signals: and the 50 threads, ended, left no notification behind (the program's capabilities to notifications as before) ok" \
        "signals: signals to the process while 60 threads that have it unblocked are made and end: each handled once, by a thread about to end or by another, none lost with a thread ok" \
        "signals: and no signal state of an ended thread is left on the list ok" \
        "signals: and the 60 threads, ended, left no notification behind ok" \
        "signals: 400 signals to the process while three threads that have it unblocked are in critical sections and poll in turn: each handled, none left to wait while they poll ok" \
        "signals: 60 signals to the process, each chosen for a thread that ends as the signal thread comes back to it: each handled once, by that thread or by the one that stays ok" \
        "signals: a read of an unmapped address: SIGSEGV, SEGV_MAPERR, si_addr the address ok" \
        "signals: a write through a null pointer: SIGSEGV, SEGV_MAPERR, si_addr ok" \
        "signals: siglongjmp out of the handler: SIGSEGV isn't left blocked ok" \
        "signals: a write to a read-only page: SIGSEGV, SEGV_ACCERR, si_addr the address ok" \
        "signals: the handler makes the page writable and returns: the write runs again and is done, once ok" \
        "signals: a jump to an unmapped address: SIGSEGV, si_addr the address ok" \
        "signals: a read of a file's mapping past its end: SIGBUS, BUS_ADRERR, si_addr the address (its first page reads) ok" \
        "signals: an integer division by zero: SIGFPE, FPE_INTDIV ok" \
        "signals: ud2: SIGILL, ILL_ILLOPC ok" \
        "signals: int3: SIGTRAP, TRAP_BRKPT, and on after the handler returns ok" \
        "signals: a signal preemptor (hurd_safe_copyin, _copyout, _memset): a fault in its range is its error, the SIGSEGV handler not run; no fault, no error ok" \
        "signals: a preemptor over a file's mapping (pager_memcpy's case): a page past the end is its error (SIGBUS's), a page of the file is copied ok" \
        "signals: after them a fault is the handler's again ok" \
        "signals: setitimer(ITIMER_REAL), an interval of 20 ms: SIGALRM again and again, no oftener than that; getitimer; stopped, no more come ok" \
        "signals: 200 timers stopped at about the time an alarm is due: no alarm after setitimer has returned ok" \
        "signals: 200 timers stopped so with the thread in page faults as the alarm comes: no alarm after setitimer has returned ok" \
        "signals: a one-shot timer of 50 ms ends a sleep at its time, once ok" \
        "signals: alarm: the time left of the one before; SIGALRM after a second ends pause ok" \
        "signals: the FPU: XMM0-15, MXCSR, the x87 control word and st(0) as they were after a handler that overwrote them all, 100 times ok" \
        "signals: the FPU: the x87 operand pointer, above 4 GB, as it was after a handler that ran an x87 instruction of its own (compared where this machine keeps it: said below) ok" \
        "signals: msg_sig_post with a stranger's port, or none, as its proof: EPERM, nothing delivered; with the task's: delivered ok" \
        "signals: msg_sig_post with a signal number out of range: EINVAL (0: nothing, no error) ok" \
        "signals: 12 routines of the message port, each with a stranger's port and with none where the task's or the auth port belongs: EPERM, nothing done; the 4 with arrays of ports MIG_BAD_ARGUMENTS whoever asks ok" \
        "signals: msg_get_env_variable answers whoever has the message port, as on the Hurd (no proof is asked for) ok" \
        "signals: with the task's port: msg_get_init_int answers; an index out of range EINVAL, a descriptor out of range EBADF ok" \
        "signals: a forged fault message to the message port: MIG_BAD_ID, no signal ok" \
        "signals: procstub refuses bad pids (ESRCH), process groups, signal numbers, wait statuses and flags (EINVAL), a session's leader's setpgid (EPERM), a routine it doesn't serve (MIG_BAD_ID, decision 0034) and a port that is no process (EOPNOTSUPP) ok" \
        "signals: procstub: a routine's number with no arguments, too many, or a false length MIG_BAD_ARGUMENTS, a number that is nobody's MIG_BAD_ID ok" \
        "signals: procstub: the process is as it was after them (its pids, its message port; kill of itself finds it) ok" \
        "signals: the other process: procstub's second (its pid, its parent this one, the same process group and session), at work ok" \
        "signals: SIGUSR2 to the other process by its pid and by the group, and SIGTERM, reach its handlers (and the group's this one) ok" \
        "sigvictim: SIGUSR1 to its parent sent ok" \
        "signals: the other process's SIGUSR1 to this one reaches its handler (it says so): both go on ok" \
        "signals: SIGSTOP to itself: stopped, every thread (a spinning one saw the gap), until the other process's SIGCONT; its handler ran ok" \
        "signals: the other process stops itself (its count stands still) and goes on at this one's SIGCONT (by the session port); its handler ran ok" \
        "signals: the other process ends by a fault with SIGSEGV at its default (the root and procstub say its status); kill of it then: ESRCH ok" \
        "procstub: pid 2 marked stopped by signal 17" \
        "procstub: pid 2 marked continued" \
        "procstub: pid 3 marked stopped by signal 17" \
        "procstub: pid 3 marked continued" \
        "procstub: pid 3 marked its exit, status 11" \
        "glibcroot: the second client ended, exit status 11" \
        "signals: all ok" \
        "procstub: pid 2 marked its exit, status 15" \
        "glibcroot: exit status 15, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# A handler whose stack isn't mapped ("glibctest sigbomb"): the frame can't
# be written, and the program ends by SIGILL, as on the Hurd.
for cpus in "" kvm-smp2-; do
    run ${cpus}sigbomb 1 "sigbomb: a signal whose handler's stack isn't mapped" \
        "procstub: pid 2 marked its exit, status 4" "glibcroot: exit status 4, code 0" \
        "glibcroot: all ok" "root task exited with code 0"
done
# More pages written than mm lets the task have ("glibctest sigoom", 96 MiB
# against MM_TASK_PAGES' 64): mm passes the fault on, and the program ends
# by SIGBUS (10, as the Hurd numbers it). It hung before the signal thread
# and the fault thread had their stacks' pages from the start: each faulted
# for a stack page of its own, which mm had none for either.
for cpus in "" kvm-smp2-; do
    run ${cpus}sigoom 1 "sigoom: writing more pages than there are" \
        "procstub: pid 2 marked its exit, status 10" "glibcroot: exit status 10, code 0" \
        "glibcroot: all ok" "root task exited with code 0"
done
# Phase 7 step 5, part 2: threads' stacks freed (glibctest's "stacks" mode,
# user/glibctest/stacks.c; the plan's design of it, item 9), mm's default
# 256 regions for the task: 5 000 threads made and ended (joined, detached,
# by four makers at once) with none refused and the program's regions no
# more after than after the first round and the limit of idle stacks; the
# idle stacks down to the limit (16, 40 MiB) at the next creation; a stack
# used again with a larger, a smaller and no guard; the stack pointer's
# alignment, stacks of 16 KiB and of one page, a supplied stack's edges;
# a supplied stack not written after pthread_join has returned, and
# written over at once 4 500 times (every join variant), detached threads
# on supplied stacks; signals sent to threads as they end; pthread_create
# refused at each of its steps (the addresses, mm's regions with and
# without idle stacks, the guard's region, the kernel's objects) with
# nothing left behind. 1, 2 and 4 CPUs, emulated and under KVM. Skipped
# where STUBFS or GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}stacks 1 \
        "glibcroot: stubfs and procstub started, their ports given" \
        "stacks: a first round (20 joined, 20 detached, 4 threads making 6 each): none refused ok" \
        "stacks: 2000 threads made and joined: none refused ok" \
        "stacks: 2000 detached threads (1000 by their attributes, 1000 by pthread_detach): none refused ok" \
        "stacks: 4 threads making and joining 250 threads each at once, of three stack sizes: none refused ok" \
        "stacks: the program's regions after 5000 threads: no more than after the first round and 16 idle stacks ok" \
        "stacks: 60 threads alive at once, then ended: at the next creation at most 16 of their stacks are mapped ok" \
        "stacks: 8 threads on stacks of 8 MiB alive at once, then ended: at the next creation at most 4 of their stacks are mapped (40 MiB) ok" \
        "stacks: a new stack with a guard of one page: a touch of the guard is SIGSEGV, the page above it usable ok" \
        "stacks: the next thread of that size is on the same stack ok" \
        "stacks: used again with a larger guard (3 pages): the guard's first and last bytes are SIGSEGV, the page above usable ok" \
        "stacks: used again with a smaller guard (1 page): the guard is SIGSEGV, the page above it (the old guard's) usable ok" \
        "stacks: used again with no guard: its first page (the old guard) usable ok" \
        "stacks: used again with a guard of 2 pages after none: the guard is SIGSEGV, the page above usable ok" \
        "stacks: used again with the same guard: the guard is SIGSEGV, the page above usable ok" \
        "stacks: no fault but the guards' ok" \
        "stacks: a thread's start routine on a stack of htl's: its frame aligned as the ABI has it ok" \
        "stacks: a stack of 16 KiB, twice (the second on the first's): the thread runs, 8 KiB of it used ok" \
        "stacks: a stack of one page, twice: the thread runs, 1 KiB of it used ok" \
        "stacks: a thread on a stack the program supplied: its frame aligned ok" \
        "stacks: and inside the stack supplied ok" \
        "stacks: the bytes each side of it, and its last 8 bytes, are as the program left them ok" \
        "stacks: 300 threads on a stack the program supplied: none writes to it after pthread_join has returned ok" \
        "stacks: 3000 threads on a stack the program supplied, the stack written over as soon as pthread_join returns: every one ran and was joined ok" \
        "stacks: 500 more, joined by pthread_tryjoin_np ok" \
        "stacks: 500 more, joined by pthread_timedjoin_np ok" \
        "stacks: 500 more, joined by pthread_clockjoin_np ok" \
        "stacks: 4500 ran in all; the bytes each side of the stack are whole ok" \
        "stacks: 200 detached threads on supplied stacks (100 by their attributes, 100 by pthread_detach): every one made, every one ran ok" \
        "stacks: 50 threads made and joined after them ok" \
        "stacks: 1500 threads, each sent 24 signals by pthread_kill as it ends: no signal is taken by a thread it was not sent to ok" \
        "stacks: and no signal state is left for a thread that has ended ok" \
        "stacks: a signal state asked for by the name of a thread that has ended: none is made ok" \
        "stacks: pthread_create with a stack of 64 TiB: EAGAIN, no region more ok" \
        "stacks: mm out of regions, idle stacks there: a thread of another size is made (the idle ones unmapped, the map tried again) ok" \
        "stacks: mm out of regions, no idle stack: EAGAIN (twice), the regions as before ok" \
        "stacks: one region free: EAGAIN at the guard, and the stack is unmapped again (the one region free after, as before) ok" \
        "stacks: two regions free: the thread is made ok" \
        "stacks: one region free, an idle stack there: the thread is made (the idle one unmapped for the guard's region) ok" \
        "stacks: the task out of kernel objects: pthread_create is EAGAIN with none, one and two objects free (no thread, no notification, no scheduling context) and succeeds with three ok" \
        "stacks: no refused creation left its stack mapped ok" \
        "stacks: 30 threads made and joined after all that ok" \
        "stacks: all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# 68 threads alive at once, the program's first (htl's table of threads,
# 64 entries at first, grown into memory malloc had been given dirty: what
# walks it must stop at the entries in use); then the
# first thread ends by pthread_exit and is joined by another, which
# makes 20 threads more and ends the program ("glibctest stacksmain": the
# first thread's last instructions, which end it before its capability is
# deleted).
for cpus in "" kvm-smp2-; do
    run ${cpus}stacksmain 1 \
        "stacksmain: 68 threads alive at once, htl's table of threads grown into memory written before: every one made, found by pthread_kill and joined ok" \
        "stacksmain: the first thread ended by pthread_exit and was joined, its status as given ok" \
        "stacksmain: 20 threads made and joined after it ok" \
        "stacksmain: all ok" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" "root task exited with code 0"
done
# Phase 7 step 6: fork, wait and SIGCHLD (glibctest's "fork" mode,
# user/glibctest/fork.c; the plan's design of step 6, item 7): fork, _exit
# and waitpid, WNOHANG, WUNTRACED, ECHILD, 500 children one after another
# and 30 at once, a child killed by SIGSEGV, an orphan reaped by procstub,
# a waiter killed with its wait held (a zombie and a live child of its);
# memory private across the fork, a file MAP_SHARED and MAP_PRIVATE, a
# file's page flushed under two tasks; a multithreaded parent whose
# children take every lock, make threads and fork again; a thread stopped
# holding a descriptor's cell; pthread_atfork's
# order; the child's capability space read slot by slot; a descriptor's
# shared offset; kill of a child, of the parent and of a group, each with
# its sender's pid (step 9's follow-up); SIGCHLD's
# siginfo (a handler's and sigtimedwait's), none of a child already waited
# for (step 9's follow-up), a waitpid its own child's SIGCHLD interrupts
# given the child, not EINTR (the second follow-up), a parent that ignores it, a deaf parent; proc_pid2task's
# proof; fork with mm out of tasks and a parent killed mid-fork, nothing
# left behind (glibcroot's last check: mm has forgotten every task and has
# every page). 1, 2 and 4 CPUs, emulated and under KVM. Skipped where
# STUBFS or GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}fork 1 \
        "glibcroot: stubfs and procstub started, their ports given" \
        "fork: fork, _exit (42), waitpid: the child's pid and status ok" \
        "fork: (a child's write to its standard output)" \
        "fork: (a child's write to its standard error)" \
        "fork: (a child's printf)" \
        "fork: a child writes to its standard output and error (the root's console, passed on by fork): it lives, its status ok" \
        "fork: the child's first state: its TLS (a __thread variable's address and value), its thread, the FPU's control words (MXCSR, x87) the parent's ok" \
        "fork: 500 children one after another: each one's status ok" \
        "fork: 30 children at once: wait gives each one's status once, then ECHILD ok" \
        "fork: when it ends, procstub reaps it (nobody waits for it) ok" \
        "fork: a waiter killed in waitpid (its reply held by procstub), 70 times: its zombie reaped, its live child given to pid 1, a wait after them answered ok" \
        "fork: a write in either is not seen by the other (static data, 1 MiB of heap) ok" \
        "fork: a file's page flushed (truncated, grown again) while two tasks map it: zeros in both ok" \
        "fork: and a fourth thread making and joining threads all the while ok" \
        "fork: and a fifth reading a worker's registers all the while: never refused ok" \
        "fork: a fork while another thread holds a descriptor's cell (in a Hurd critical section): the child writes on it, the parent's thread goes on ok" \
        "fork: pthread_atfork: prepare in reverse order, parent and child in order ok" \
        "fork: the child's capability space, every slot read: nothing of the parent's threads, task, regions or receive rights ok" \
        "fork: a kill's sender: si_pid is the child's own for its own kill, its parent's for the parent's, the child's in the parent's handler; si_code SI_USER each ok" \
        "fork: SIGCHLD with SA_SIGINFO: si_pid, si_status 5, si_code CLD_EXITED ok" \
        "fork: 300 children one after another, each waited for: no SIGCHLD of a child already waited for (procstub answers a wait after the child's SIGCHLD) ok" \
        "fork: 300 children one after another, waitpid called once for each under a SIGCHLD handler without SA_RESTART: never EINTR, the handler seen before waitpid returns each time (procstub answers a wait interrupted for its own child's SIGCHLD with the child) ok" \
        "fork: sigtimedwait for SIGCHLD (blocked), pending and waited for: si_pid, si_status, si_code CLD_EXITED ok" \
        "fork: kill of a group (kill (-pgrp)): the child and its two children ended by SIGTERM (theirs reaped by procstub) ok" \
        "fork: a child whose six threads take and leave the proc port's cell all the while is ended by SIGTERM, 20 times (no thread is stopped with a cell's lock held) ok" \
        "fork: fork with mm out of pages for the children's page tables (its clone refused): EAGAIN ok" \
        "fork: once they are reaped, as many again (nothing left behind) ok" \
        "fork: and mm has every task back: as many children as before ok" \
        "fork: all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# The same image with a tree of 12 tasks (glibctest's "forkfill"): fork
# with mm out of tasks, where the fork runs above meet mm's pages for page
# tables first.
for cpus in "" kvm-smp1- kvm-smp4-; do
    run ${cpus}forkfill 1 \
        "glibcroot: stubfs and procstub started, their ports given" \
        "fork: fork with mm out of tasks (a tree of 12: the program and 11 children): EAGAIN ok" \
        "fork: once they are reaped, as many again (nothing left behind) ok" \
        "fork: a parent ended between mm's clone and its confirmation: killed (SIGKILL, procstub's) ok" \
        "fork: and mm has every task back: as many children as before ok" \
        "forkfill: all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# Phase 7 step 7: exec and posix_spawn (glibctest's "exec" mode,
# user/glibctest/exec.c; the plan's design of step 7, item 11): execve of a
# second program from stubfs's archive (/bin/program, built by execstub:
# arguments, environment, working directory, umask, pid, parent, children),
# descriptors, signals and a kill during an exec, other threads busy, 200
# execs in a chain and 500 children that each exec with mm's and the
# kernel's counts level after, every failure with the caller whole, the
# caller killed before and after the point of no return, a builder past
# its use, posix_spawn's attributes, file actions and errors, setpgid of a
# child that has called exec, execvp, fexecve, execstub destroyed. 1, 2 and
# 4 CPUs, emulated and under KVM. (Not among the lines: whether execstub
# was destroyed inside a request or between two, which the run says: on
# one CPU it is never found inside one.) Skipped where STUBFS or GLIBCTEST
# is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}exec 1 \
        "glibcroot: the program built by execstub from /bin/program (stubfs's archive)" \
        "exec: execve of a second program from stubfs: its arguments, environment, working directory and umask; the same pid and parent; the old program's child still waitable ok" \
        "exec: descriptors: kept with their offsets, FD_CLOEXEC ones closed, a dup'ed one closed only with the last (the server sees the last sender go), 200 open at once ok" \
        "exec: signals: the mask and the ignored kept, handlers reset, a pending one delivered ok" \
        "exec: a kill sent during an exec, the caller held just before the point of no return: delivered to the new program ok" \
        "exec: a kill sent just after the point of no return (the old threads stopped, the new task pending): delivered to the new program ok" \
        "exec: a kill sent at 20 other moments of an exec: never lost ok" \
        "exec: the old program's message port forgotten at the point of no return: a proc_getmsgport asked then waits for the new program's, and gets that one ok" \
        "exec: at the point of no return, before the new task is started, the old program's other threads stand still (10 times, 20 ms each) ok" \
        "exec: execve with other threads busy at malloc, stdio and RPCs, 10 times: none is seen again ok" \
        "exec: 200 execs in a chain, each the same process: the last one's status ok" \
        "exec: 500 children that each exec: each one's status ok" \
        "exec: after them mm's tasks and its free pages as they were (to the page), its records sound ok" \
        "exec: and the kernel's objects, threads, spaces, leaves and page-table pages as they were ok" \
        "exec: 1100 more execs in a chain and 600 more children (more of each than the kernel has badge accounts, 1024): none refused, and the counts still as they were ok" \
        "exec: of a file with no execute bit: EACCES, the caller whole ok" \
        "exec: of a file opened for execution whose execute bit went since (file_exec_paths' own check): EACCES, the caller whole ok" \
        "exec: of a program with an interpreter (PT_INTERP: step 10's): ENOEXEC, the caller whole ok" \
        "exec: with 130 KiB of arguments: E2BIG, the caller whole ok" \
        "exec: execve with mm out of tasks (a tree of 12, full): EAGAIN, the caller whole ok" \
        "exec: execve with mm out of pages (its tree at its ceiling, a build of more pages than are left): ENOMEM, the caller whole ok" \
        "exec: and once the pages are given back another process's kill reaches it, and a child execs again ok" \
        "exec: the caller killed during an exec, before the point of no return: its parent's wait ends (killed), no child left ok" \
        "exec: the caller killed after the point of no return, the new task still pending: its parent's wait ends (killed), no child left ok" \
        "exec: a builder used after BUILT (a mapping asked for): refused, MM_E_STATE ok" \
        "exec: a builder asked to cancel another task, or to keep its own: refused, MM_E_RANGE; the other task's builder still good ok" \
        "exec: posix_spawn: addopen, adddup2, addclose, addchdir_np; SETSIGMASK, SETSIGDEF, SETPGROUP; the child's pid and status ok" \
        "exec: posix_spawnp by PATH: addfchdir_np, addclosefrom_np; the spawner's group and session ok" \
        "exec: posix_spawn's errors in the parent: ENOENT, EACCES, ENOEXEC, a file action's ENOENT and EBADF, posix_spawnp's ENOENT; no pid written ok" \
        "exec: setpgid of a fork's child: done before its exec, EACCES once it has called exec ok" \
        "exec: fexecve: the program by its descriptor ok" \
        "exec: (a new program's write to its standard output)" \
        "exec: descriptors 0, 1 and 2 open in a new program, and its write to its standard output (the root's console, passed on by execve) ok" \
        "exec: a new program (by execve, by posix_spawn) forks and waits at once: waitpid has the child and its status, three times ok" \
        "exec: execve with execstub gone: an error, the caller whole ok" \
        "exec: with execstub gone posix_spawn fails in the parent and leaves no child and no task ok" \
        "exec: the mode's end does not wait for its watchdog's sleep ok" \
        "exec: all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# Phase 7 step 8: the client-recovery skeleton (glibctest's "recover" mode,
# user/glibctest/recover.c; glibc/sysdeps/joist/joist-recover.c; the plan's
# design of step 8): a file's record (its path from the root, st_ino and
# st_gen, class, and after each io_read, io_write and io_seek the offset
# the reply reported, as lseek's), paths under chdir, fchdir and openat,
# one record a description (dup, dup2, close), the bound on a path, the
# records across fork and exec; then the root destroys stubfs: read on
# the descriptor is -1 with EIO (no Mach error, no SIGLOST), the same
# through the current and the root directory, and the records say gone;
# and (step 9) mkdir, unlink, rmdir, rename, link and symlink, whose RPC is
# on a port the call looked up, EIO too (__hurd_fail's, glibc-patches/0015).
# 1, 2 and 4 CPUs, emulated and under KVM. Skipped where STUBFS or
# GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}recover 1 \
        "glibcroot: the program built by execstub from /bin/program (stubfs's archive)" \
        "recover: at the start: the root directory's record is \"/\" (inherited across exec, its identity asked) ok" \
        "recover: the standard descriptors: inherited across exec, unrecoverable ok" \
        "recover: its record: recoverable, its path from the root ok" \
        "recover: the record's st_ino and st_gen are io_stat's ok" \
        "recover: its flags, one descriptor, the auth slot empty ok" \
        "recover: after a write of 4 KiB: the offset io_write's reply reported, as lseek ok" \
        "recover: after lseek (SEEK_SET): io_seek's ok" \
        "recover: after a read of 100 bytes: the offset io_read's reply reported, as lseek ok" \
        "recover: a pread leaves it (an offset of its own) ok" \
        "recover: a pwrite leaves it ok" \
        "recover: after lseek (SEEK_CUR) ok" \
        "recover: after lseek (SEEK_END) ok" \
        "recover: F_SETFL's open modes in the record; an appending write reports the end ok" \
        "recover: the file opened again: another record, the same identity, its own offset ok" \
        "recover: chdir (\"/rd\"): the current directory's record is its path, recoverable ok" \
        "recover: open of a relative name: its path from the root ok" \
        "recover: openat under it: the path built from the directory's own record ok" \
        "recover: nothing resolved (\"..\" stays) ok" \
        "recover: an absolute name under a directory descriptor: from the root ok" \
        "recover: fchdir: the current directory's record is the descriptor's path ok" \
        "recover: dup: one record, two descriptors, one offset ok" \
        "recover: dup2 over an open descriptor: that one's record let go, this one's counted ok" \
        "recover: the last closed: the record is gone ok" \
        "recover: a current directory whose path would pass 4096 bytes: chdir succeeds, its record has no path (unrecoverable) ok" \
        "recover: a file opened under it: the open succeeds, unrecoverable, its identity kept ok" \
        "recover: a path of 4093 bytes: kept ok" \
        "recover: a path that would be 4099 bytes: the open succeeds, its record unrecoverable (the path too long) ok" \
        "recover: fork: the child has a copy of the records, and changes its own ok" \
        "recover: the parent's record as it was (the offset last reported to it) ok" \
        "recoverchild: a descriptor that came through exec: its record marked inherited across exec, unrecoverable, no path ok" \
        "recoverchild: its st_ino and st_gen: the ones the old program saw ok" \
        "recoverchild: no offset reported yet; its dup counted in the same record ok" \
        "recoverchild: after a read: the offset reported; the class stays ok" \
        "recoverchild: a file it opens itself is recoverable ok" \
        "recover: exec: the new program's records are marked inherited across exec ok" \
        "glibcroot: stubfs destroyed at the program's asking" \
        "recover: the root destroyed stubfs ok" \
        "recover: read on its descriptor: -1 with EIO ok" \
        "recover: not a Mach error: a POSIX one ok" \
        "recover: and no SIGLOST ok" \
        "recover: its record: gone (the request was never sent), and all a reconnect needs still there: path, identity, offset 130 ok" \
        "recover: read again, write, lseek, fstat, pread, ftruncate: EIO each, the record's offset unchanged ok" \
        "recover: openat under the directory descriptor: EIO ok" \
        "recover: open of a relative name (the current directory's server gone): -1 with EIO ok" \
        "recover: the current directory's record: gone, its path kept ok" \
        "recover: open of an absolute name (the root directory's server gone): -1 with EIO ok" \
        "recover: the root directory's record: gone ok" \
        "recover: mkdir, unlink, rmdir, rename, link, symlink in the dead server's directories (a port the call looked up): -1 with EIO each ok" \
        "recover: still no SIGLOST ok" \
        "recover: close still closes, and ends the record ok" \
        "recover: all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# p7-exec3: stubfs's limits for file_exec_paths (glibctest's "execlimits"
# mode, exec.c's limits_mode; user/stubfs/stubfs.c's EXEC_WAITING and the
# 10 s its call to the exec server may take), with an exec server that is
# late or silent on request (execstub-slow.elf: user/execstub built with
# EXECSTUB_TEST_DELAYS): an answer 3 s late is waited for; with 8 execs
# unanswered a ninth is refused (EAGAIN) and the 8 are served; an answer 13
# s late is ETIMEDOUT after 10 s with the caller whole, and changes nothing
# when it comes; of 8 callers of a server that never answers the k-th has
# its ETIMEDOUT after 10 k seconds, a ninth EAGAIN. About two minutes a
# boot, by the clock. Under KVM on 1 CPU; with SELFTEST_LONG set (Phase 7's
# longer runs; the owner, 2026-12-24, to keep kernel check short) also
# emulated on 1 CPU and under KVM on 2 and 4. Skipped where STUBFS or
# GLIBCTEST is unset.
for cpus in kvm-smp1- ${SELFTEST_LONG:+emu kvm-smp2- kvm-smp4-}; do
    [ "$cpus" != emu ] || cpus=
    run ${cpus}execlimits 1 \
        "glibcroot: the program built by execstub from /bin/program (stubfs's archive)" \
        "exec: a child execs through execstub-slow; a failed execve leaves the caller whole ok" \
        "exec: an exec server 3 s late with its answer: the exec waits for it, and the new program runs ok" \
        "exec: with 8 execs unanswered (one held by the exec server, 7 waiting in stubfs) a ninth is refused at once: EAGAIN ok" \
        "exec: the 8 are all served, each new program's status its own ok" \
        "exec: and then a ninth runs ok" \
        "exec: an exec server later than 10 s with its answer: execve fails with ETIMEDOUT after 10 s, the caller whole ok" \
        "exec: its late answer changes nothing: mm's tasks, the kernel's threads and spaces as before, mm's records sound ok" \
        "exec: and the next exec runs ok" \
        "exec: with 8 execs waiting for an exec server that never answers, a ninth is refused: EAGAIN ok" \
        "exec: each of the 8 fails with ETIMEDOUT, its caller alive to say so ok" \
        "exec: the k-th after 10 k seconds (one call at a time, 10 s each): the last after 80 s ok" \
        "exec: after them mm's tasks as before (each caller cancelled its new task), its records sound ok" \
        "exec: and 8 more execs run, one after another: nothing of stubfs's 8 is left taken ok" \
        "execlimits: all ok" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
# Phase 7 step 9: the exit program (user/exitprog/exitprog.c; the plan's
# exit criterion and its design of step 9): a plain POSIX program using
# files, fork, exec, signals and threads, statically linked with Joist's
# glibc, run from stubfs's archive (/bin/exitprog) with stubfs, procstub
# and execstub. It must exit 0, and its transcript must be the one the
# same source gives on Linux (user/exitprog/exitprog.linux.txt, made by
# tools/phase7/exitprog-linux.sh), line for line. 1, 2 and 4 CPUs,
# emulated and under KVM. Skipped where STUBFS or GLIBCTEST is unset.
for cpus in "" smp2- smp4- kvm-smp1- kvm-smp2- kvm-smp4-; do
    run ${cpus}exitprog 1 \
        "glibcroot: the program built by execstub from /bin/exitprog (stubfs's archive)" \
        "exitprog: its directory is empty at the end, and removed: ok" \
        "exitprog: [0-9]* checks, all ok" \
        "procstub: pid 2 marked its exit, status 0" \
        "glibcroot: exit status 0, code 0" \
        "glibcroot: all ok" \
        "root task exited with code 0"
done
exit $fail
