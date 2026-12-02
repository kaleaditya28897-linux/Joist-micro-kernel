# The benches at the Phase 6 exit

The translator bench (`kvm-smpN-pagertr-bench`: libpager's test translator
and its client `pagertest`, `-DGT_PAGER_BENCH`) and `pagerd`'s bench
(`pageroot` built with `-DMMC_FILES -DPAGEROOT_BENCH`), on c660763 (the
timer moved only sooner, 0017's amendment; `mm`'s watcher). Both are
outside `make check`. 5 boots on one CPU and 3 on two, each a fresh
kernel, under KVM on joist-dev2 (nested on the P53, so the VM's figures).
Cycles of the TSC. Summarised by step 7's
`/srv/joist/handoff/p6-step7/scripts/summarize.py`, unchanged; the logs
were renamed to its `pagertr-c1-1.log` form, dropping `-lazy`. The kinds
are as in `../stall/` and `../step7-libpager/measurements.txt`.

Two runs:

- `logs/`, `summary.txt`: the exit run's own (`chain.sh`, 2026-12-01
  21:37:53-21:38:38 UTC). **Not quiet:** the P53 was also running up to
  four jobs of the hand-off's own (the refinement test's seed scan). Every
  figure is 15-20 % above the stall's.
- `logs-rerun/`, `summary-rerun.txt`: the same, again (`bench-rerun.sh`:
  `chain.sh`'s bench part, same build, 2026-12-01 22:20:43-22:21:15 UTC),
  with nothing else running on the P53. **The exit's figures.**

All 16 boots of each run ended well: "glibcroot: all ok" (the translator)
or "pagebench: done". None said "mm didn't forget the translator", the
teardown leak that `mm`'s watcher fixed.

Medians of the boots' medians (cycles), the quiet run against the stall's
(`../stall/bench-summary.txt`, the same rule on a0d0d83):

| | 1 CPU: exit | 1 CPU: stall | 2 CPUs: exit | 2 CPUs: stall |
|---|---:|---:|---:|---:|
| A fault from the translator through libpager | 59 044 | 60 426 | 483 816 | 353 530 |
| A fault on a page `mm` has (second mapping) | 5 942 | 5 936 | 23 790 | 23 116 |
| libpager's round trip, `PG_UNLOCK` refused | 2 890 | 2 942 | 3 184 | 3 228 |
| `pagerd`: a read fault, cached file page | 3 610 | 3 624 | 3 814 | 3 832 |
| `pagerd`: a read fault, page from the pager | 17 930 | 18 914 | 248 144 | 255 152 |
| `pagerd`: a demand-zero write fault | 6 986 | 6 992 | 7 174 | 7 200 |
| `pagerd`: `mm` request round trip (`MM_REQ_ID`) | 1 494 | 1 450 | 1 582 | 1 542 |

On one CPU the exit is the stall's figures again. On two CPUs `pagerd`'s
fault from the pager is too. The translator's fault from the pager is 37 %
above the stall's (483 816 against 353 530; 560 824 in the loaded run).
Each boot agrees closely (479 290 to 485 322), so it is not noise between
boots. These 2-CPU figures belong to step 6's question 5 (each woken thread
lands on the other, halted vCPU, ~30 us under nested KVM). Whether c660763's
watcher thread in `mm` changed the placement is not known. To be measured
on bare metal (the owner: at the very end).
