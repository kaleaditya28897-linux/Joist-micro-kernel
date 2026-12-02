# glibc's own tests at the Phase 6 exit

glibc 2.43's own tests, as Phase 5's exit ran them
(`../../phase5-data/step11-glibc-tests/`): linked static by
`tools/phase5/glibc-tests-link.sh` on the P53 from the glibc built for
c660763 (`~/joist-p5s10/wg`; Joist's own `mmap.c` and `msync.c` new since
Phase 5), each booted alone under `user/glibcroot` by
`tools/phase5/glibc-tests-run.sh` with Phase 5's exit specs (arguments,
environment, stdin), on joist-dev2 (KVM), 1 CPU, 4 at once. Settings as
Phase 5's: `mm`'s 64 MiB pool, of which the program may have 32 MiB; 3 MiB
stack; 60 s. 3 060 tests run, as in Phase 5. Run 2026-12-01
21:39-22:20 UTC (`chain2.sh`), the kernel, `mm` and glibcroot built from
c660763.

- `results-1cpu.txt`: the run, a line a test.
- `comparison.txt`: against Phase 5's record (`results-specs-1cpu.txt`
  with `results-malloc-stdlib-nodyn.txt`'s lines in place of its own).
- `rerun-alone.txt`: the 21 tests whose result changed, rerun one at a time
  on the quiet machine (same build). All 21 came out as in the run.
- `rerun-2304-objects.txt`: a diagnostic, not a result. The same tests,
  but 17 of them (`rt/` and `time/` left out), on a scratch copy of the
  tree whose kernel has 2 304 objects (`JOIST_MAX_OBJECTS`, the kernel
  Makefile's `KSIZES`), not 2 048.

| | Phase 5's exit | Phase 6's exit |
|---|---:|---:|
| PASS | 1 938 | 1 930 |
| UNSUPPORTED | 41 | 41 |
| FAIL | 1 003 | 1 000 |
| TIMEOUT | 21 | 14 |
| NO-STATUS | 57 | 75 |

The 4 at once shared the P53 with jobs of mine for its first half-hour
(the hand-off's findings). The rerun alone changed nothing.

## The 21 changes

| test | Phase 5 | exit | why |
|---|---|---|---|
| math/test-double-fromfp, -fromfpx, test-float32x-fromfp, -fromfpx, test-float64-fromfp, -fromfpx | PASS | NO-STATUS | **the kernel's objects:** the root stops at "root: frame_split failed with 5" (`J_E_NOMEM`) while it loads the program |
| malloc/tst-interpose-nothread, -static-nothread, -static-thread, -thread | FAIL 1 | NO-STATUS | the same |
| stdlib/tst-strtod-round | FAIL 1 | NO-STATUS | the same |
| htl/tst-rwlock-tryrdlock-stall, -trywrlock-stall | PASS | NO-STATUS | **the kernel's objects:** `mm` passes a write fault in a writable region `SIGBUS`/`BUS_ADRERR` ("no page to be had"), its pool 16 235 pages free; no exception handler, so the program ends (`MM_REPORT_REFUSED`, below) |
| resolv/tst-resolv-res_init-multi | PASS | FAIL 1 | **the kernel's objects:** `pthread_create`: "Resource temporarily unavailable" |
| htl/tst-cancel28, rt/tst-timer, rt/tst-timer4, time/tst-clock_nanosleep | TIMEOUT | NO-STATUS | a thread's `#GP` (cancel28 after `__pthread_do_cancel`'s "invalid argument", as in Phase 5). With 0027 and no exception handler the task ends; before it, the thread alone ended and the program waited out its 60 s |
| htl/tst-thrd-detach | TIMEOUT | NO-STATUS | the same, with a page fault: a jump to address 0, passed `SIGSEGV`/`SEGV_MAPERR` by `mm` (`MM_REPORT_REFUSED`) |
| math/test-float128-fma | TIMEOUT | FAIL 1 | it now finishes inside 60 s (7 784 errors), alone too. Failing either way (Phase 5: "not rerun; a timeout on a loaded machine likely") |
| string/test-strncmp-nonarray | TIMEOUT | PASS | Phase 5's was load: it passed alone then |

**The kernel's objects (14 tests).** In `rerun-2304-objects.txt`, the
diagnostic copy with 256 more kernel objects, every one of the 14 is back
at its Phase 5 result: the six `fromfp` tests, the two rwlock-stall tests
and `res_init-multi` PASS; the four interpose tests and `tst-strtod-round`
FAIL 1. These tests are the largest or most threaded. Phase 5's
`elf/tst-pie-bss` and `posix/tst-fnmatch5` already failed with the same
`frame_split` error (NO-STATUS then and now). So these 14 sat just inside
the glibc-test configuration's 2 048 objects, and Phase 6's `mm` takes
about 210 more at start (`MM_HELPER_QUOTA`: 196 reply objects, 4 helper
threads and their contexts, leaves, the watcher's thread and context).
That is a capacity change of the test configuration, not a wrong result.
Nothing in glibc is involved: no changed test maps a file, and Joist's new
`mmap.c` changes only file mappings.

**`MM_REPORT_REFUSED` doesn't build at c660763.** `mm.c`'s report declares
`const struct mm_region *r` inside a scope with `int r` (line 1176 against
1141; `-Wshadow`, `-Werror`). The two `MM_REPORT_REFUSED` runs above used a
scratch copy with the variable renamed (`rg`). The tree is unchanged.

If the 14 are put back, the exit's figures would be 1 939 PASS, 1 004
FAIL, 14 TIMEOUT and 62 NO-STATUS. All of the difference from Phase 5 would
then be 0027's routing (five TIMEOUT -> NO-STATUS), one test now finishing
(float128-fma) and one Phase 5 timeout from load.

**After the exit's fixes (e4a3175, 2026-12-02).** The glibc tests' kernel
has 2 560 objects (`tools/phase5/glibc-tests-run.sh`, `GT_KSIZES`; the
owner). The 21 rerun with it (`rerun-2560-objects.txt`): the 14 back at
Phase 5's results. `math/test-float128-fma` and `stdlib/tst-strtod-round`
timed out in that run, with the P53 loaded; alone and quiet, twice, they
are as in Phase 5: test-float128-fma FAIL 1 both times (7 784 errors, the
same as before the earlier timeout cut it off), tst-strtod-round FAIL 1 or
TIMEOUT (it ends right at glibcroot's 60 s limit; every failure a
`strtof128` line). No object shortage in any log.
