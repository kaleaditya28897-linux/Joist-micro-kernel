# CBMC at the Phase 6 exit

`make -C model cbmc CBMC_JOBS=1`: every operation of `CBMC_OPS` (30: 0, 1,
2, 4, 5, 7-18, 20-30, 34, 35), one at a time. Run on c660763's files on
pve1's container 100 (26 GB), 2026-12-01 16:08:54 to 2026-12-02 15:36:34
UTC (23 h 28 min). It ended "cbmc: all 30 operations verified", exit 0.
`summary.txt` is the run's own, a line an operation: seconds, failed
properties, verdict. The slowest were op 24 (10 746 s) and op 11 (9 667 s).

Not in `CBMC_OPS`, as before: 3, 6 and 19 (Phase 5's known limit), 31-33
whole (they verify only in `make cbmc-split`'s pieces, last run on the
final routing code 2026-11-24/26, one gap `33/f.u.v2.g5`). `cbmc-split` was
not rerun at this exit. What it covers has not changed since:
`kernel/core`, `kernel/include` and `model/cbmc` are the same at c660763 as
at ba0f5dd, the commit that recorded that run.
