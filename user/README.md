# user/: user programs

Small freestanding programs that run in ring 3, linked with `user.ld`.
Phase 2's run alone as the kernel's root task (`../kernel`,
`ROOT_TASK=<name>`) and use the two debug system calls, `debug_write` and
`exit`, through `sys.h` (`docs/phase2-plan.md`, steps 6 and 7). Phase 3's
use the real system calls through `lib/joist.h` (`docs/abi.md`,
*Encoding*; `docs/phase3-plan.md`, step 4).

| Program | Purpose |
|---|---|
| `hello` | The root task: the first half of Phase 2's exit criterion |
| `sysfuzz` | The system-call fuzzer: the second half. Seed and call count via `UEXTRA="-DSYSFUZZ_SEED=n -DSYSFUZZ_CALLS=n"` |
| `badptr` | Self-test: `debug_write` with a kernel-half pointer must be refused |
| `ud` | Self-test: an invalid instruction is the task's fault, not the kernel's |
| `rowrite` | Self-test: a write to read-only data is a user page fault |
| `spin` | Self-test: the timer interrupts ring 3 many times and returns cleanly |
| `sysrethole` | Self-test: `syscall` in the last bytes of the user half (the `sysret` hazard) |
| `root` | Phase 3's root task (0013): loads each boot module as a task of its own (the kernel's ELF validator, built for user mode; memory a page at a time from its pool), hands out endpoints, starts the threads. `ROOT_TASK=root MODULES="pong ping"` |
| `pong`, `ping` | Phase 3 step 4: a server answering every message plus one, and a client making `PING_ROUNDS` calls (default 1000) and reporting to the root |
| `schedroot`, `worker` | Phase 3 step 5: a root task testing the scheduler from user mode (priorities and preemption, a budget per period in user mode and in system calls, equals taking turns, donation to a passive server), and the one program it loads as every worker. `ROOT_TASK=schedroot MODULES=worker` |
| `faultroot`, `faulter` | Phase 3 step 6: a root task that is the fault handler of the tasks it starts (resume past a bad instruction, a page fault resolved by mapping, terminate, no handler, an unanswered fault, thread control), and the one program it loads, which faults as asked. `ROOT_TASK=faultroot MODULES=faulter` |
| `cascaderoot` | Phase 3 step 7: destroys a chain of tasks with full capability tables while a higher-priority ticker (`worker`) measures how long it is kept waiting; and checks that everything comes back. For a kernel with larger tables (`../kernel/test/selftest.sh`). `ROOT_TASK=cascaderoot MODULES=worker` |
| `benchroot`, `ipcbench` | Phase 3 step 8: the IPC benchmark. `ipcbench` is both ends (a server loop; a client that times each `Call` with the time stamp counter, in CPU cycles against a ruler of its own, and prints least, median, 99th percentile); `benchroot` runs it in two tasks, in one, and with a server that has its own scheduling context. `ROOT_TASK=benchroot MODULES=ipcbench`, `UEXTRA=-DBENCH_CALLS=100000u` for the recorded runs |
| `smproot` | Phase 3 step 9: the multiprocessor test (CPUs run threads at once; priorities across CPUs; IPC between CPUs; a thread on another CPU stopped, read, resumed, killed; tasks destroyed while their threads run elsewhere). With `worker`. `ROOT_TASK=smproot MODULES=worker`, and more than one CPU |
| `growroot`, `fuzzchild` | Phase 3's exit: the memory-growth test. `growroot` makes and destroys tasks, threads, objects, capabilities and mappings round after round (cycles of tasks reaped, every fixed table filled to `E_NOMEM`), and checks the kernel's counters (`j_debug_counters`) don't move; `fuzzchild`, in each round, makes system calls of every kind at random. `ROOT_TASK=growroot MODULES=fuzzchild` |
| `faultinj`, `fiworker` | Phase 3's exit: the fault-injection test. Clients and servers killed at points chosen from a seed (in a Call, holding a reply capability or a saved reply, with a capability on its way, while signalling or waiting), in each of the ABI's ways; the survivors must get exactly the `E_PEER`, `E_GONE`, no-senders and dead-name notifications `docs/abi.md` says, and nothing may hang. `fiworker` is every peer: its threads carry out the root's commands one at a time (`lib/fi.h`). `ROOT_TASK=faultinj MODULES=fiworker`, seed and rounds via `UEXTRA="-DFAULTINJ_SEED=n -DFAULTINJ_ROUNDS=n"` (a failure prints how to replay its round) |
| `pageroot`, `pagerd` | Phase 6 step 6 (0033): the stress test of `mm`'s file pages. `pagerd` is a synthetic pager (0033's requests, pages a function of file and page, writes kept, fault injection and a recursive mode set by the root in its work page); `pageroot` starts `mm` and pagers and runs `mmclient`'s file roles against them (private and shared mappings, threads, msync, eviction, a hung, a killed and a dying pager), as every client's exception handler. `ROOT_TASK=pageroot MODULES="mm pagerd mmclient"`; built with `UEXTRA=-DMMC_FILES` (mmclient's file roles), and `-DPAGEROOT_BENCH` for the measurements |
| `pagertr` | Phase 6 step 8 (the step 7 design's item 6): libpager's test translator and its client, both glibc programs built outside by `../tools/phase6/pagertr.sh` (with the cross-built glibc and the Hurd's libraries, `../tools/phase5/hurd-libs.sh`). `pagertr.c` serves one file of a few MiB through libtrivfs and libpager (pages computed from their offset, written pages kept, `io_map`'s two capabilities, `file_set_size` as `pager_joist_set_size`, test windows for its own copy, counters and commands: `pagertr.h`); `pagertest.c` maps it through glibc's `mmap` and checks it, with an exception handler of its own. Started by `glibcroot` built with `-DGT_PAGER` (`-DGT_PAGER_BENCH`: the measurements); `kernel/test/selftest.sh`'s `pagertr` runs, with `PAGERTR` (the directory of `pagertr.elf` and `pagertest.elf`), `HELLO` and `GLIBCTEST` |
| `stubfs` | Phase 7 step 4 (decision 0034; the plan's design of step 4): the stub filesystem, a glibc program on libports and libpager built outside by `../tools/phase7/stubs.sh`. `fstree.c` is its tree (a table of 128 nodes, names, a 4 MiB pool of writable pages, the `ustar` archive of its read-only part parsed in place), with nothing of Joist in it: `test/` runs it on the host (`make -C user/stubfs/test check`, `mutate`). `stubfs.c` serves it: one port an open, 23 routines of `fs.defs` and `io.defs` (the design's item 4 and the six the owner added: `dir_mkfile`, `file_utimens`, `file_check_access`, `file_sync`, `file_statfs`, `io_readable`; any other `MIG_BAD_ID`), `io_map` through libpager; `-DSTUBFS_EXTRA` (`stubfs-extra.elf`) serves the first version's 8 others too. Started by `glibcroot` built with `-DGT_FS`, which maps the archive (the module `fsarchive`, made by this Makefile, or `FSARCHIVE=`) into it and gives the program its root directory; `-DGT_FS_VICTIM` starts a second client. `kernel/test/selftest.sh`'s `stubfs` runs (glibctest's `files` mode, `glibctest/files.c`), with `STUBFS` (the directory `stubs.sh` built: `stubfs.elf`, `stubfs-extra.elf`, `fsroot.o`) and `GLIBCTEST`; `../tools/phase7/mutants.sh` builds the design's three mutants for it |
| `procstub` | Phase 7 step 5's (the design of step 4, item 1): the stub process server, kept from step 4's first version, built by `../tools/phase7/stubs.sh` and started only by `glibcroot` built with `-DGT_PROC`; no step 4 test uses it |
| `lib/fi.h` | The page `faultinj` shares with each peer: a record per thread, with its command, its arguments and what the call returned |
| `lib/testroot.h` | What the test root tasks share: workers from module 0 with a shared page each, sleeping, checks |
| `lib/pagerhost.h` | A root task's synthetic pagers (`pagerd`): started and adopted by `mm`, asked to make one of their requests to `mm` (`PG_FLUSH`, `PG_SIZE`, ...), killed. `pageroot`'s, shared since Phase 7 step 6 with `mmroot`'s fork of file mappings (`ROOT_TASK=mmroot MODULES="mm mmclient pagerd"`, `UEXTRA=-DMMC_FILES`: the selftest `mmroot-files`) |
| `lib/loader.h` | For root tasks: a page allocator over the memory pool, and the loader that turns a boot module into a task |
| `lib/work.h` | The page `schedroot` shares with each worker: its role, and a count that moves only while it runs |
| `lib/joist.h` | The system calls from user mode: one raw call with every ABI register, and wrappers. Its numbers are checked against the kernel's at compile time (`../kernel/test/test_abi_user.c`) |

The self-tests are run by `make selftest` in `../kernel`.

```sh
make        # every program, into build/*.elf (clang, ld.lld)
make clean
```

These are test programs. Real user space (servers, the Hurd, glibc) starts
in later phases (§11).
