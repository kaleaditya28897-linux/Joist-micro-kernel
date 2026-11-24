# libpager on Joist: an inventory (Phase 6, ahead of step 7)

The Hurd's libpager (`libpager/`, Debian's hurd 0.9.git20261028, the
source `tools/phase5/hurd-libs.sh` builds from): 27 files, 3 028 lines. What
each part does on Mach, and what it becomes under decision 0033 (`mm` the
only pager the kernel knows; a file server answers `mm`'s `PG_*` requests
on a pager capability; `mm` answers the server's `MM_REQ_PG_*`). Written
2026-11-24 from the source, before step 7's design; nothing here is built.

## What its users implement (kept: the interface step 7 must not change)

| callback | Mach's use | under 0033 |
|---|---|---|
| `pager_read_page (upi, page, *buf, *write_lock)` | a `memory_object_data_request`: the page read into a buffer the user allocates, supplied to the kernel (deallocated with it); `write_lock`: supply it read-only | `PG_READ`: the page copied into the reply's IPC buffer, the user's buffer freed after; `write_lock` becomes a flag in the reply so `mm` maps even a `MAP_SHARED` page read-only until `PG_UNLOCK` (today `mm` always asks first: the flag lets it skip the ask) |
| `pager_write_page (upi, page, buf)` | a `memory_object_data_return`: one page written back | `PG_WRITE`, one page, from the request's IPC buffer; dropped if the page is at or past the size `mm` sent with it and the file was truncated since (the owner, 2026-11-23) |
| `pager_write_pages (upi, offset, data, length, *written)` (optional) | several pages at once | not used: one page a `PG_WRITE` (0007, 0033); `EOPNOTSUPP` is its own answer already |
| `pager_unlock_page (upi, address)` | `memory_object_data_unlock`: a page supplied locked is to be made writable (ext2fs allocates its blocks here) | `PG_UNLOCK` |
| `pager_report_extent (upi, *offset, *size)` | the object's size | `PG_HELLO`'s reply, and `MM_REQ_PG_SIZE` when it changes |
| `pager_notify_evict (upi, page)` (if asked at creation) | the kernel dropped a page | `PG_EVICTED` (best effort, as 0033 says and libpager already allows: "a page is evicted, but user is not notified") |
| `pager_clear_user_data (upi)` | the object's last send right gone | the pager port's no-senders (libports, Phase 5 step 8), when `mm` and every client have dropped it |
| `pager_dropweak (upi)` | libports' weak references | unchanged (libports) |

## Its library calls (kept as names; their insides change)

| call | Mach | under 0033 |
|---|---|---|
| `pager_create`, `pager_create_alloc` | a port in a libports bucket; `may_cache`, `copy_strategy`, `notify_on_evict` | the same port, now a pager capability; `may_cache` and `copy_strategy` have no meaning (`mm` always caches; no copy strategies): accepted and ignored |
| `pager_start_workers`, `pager_inhibit_workers`, `pager_resume_workers` | libpager's own worker threads over a request queue (`demuxer.c`, 438 lines) | libports' bounded pool (Phase 5 step 8) serving 0033's requests; inhibit and resume kept |
| `pager_get_port`, `pager_create_ro_port` | the object's port; a read-only one | the pager capability, and one without write (`MM_REQ_MAP_FILE`'s `fwrite`) |
| `pager_sync`, `pager_sync_some` | `memory_object_lock_request` to clean | `MM_REQ_PG_SYNC` |
| `pager_flush`, `pager_flush_some` | `lock_request` to flush | `MM_REQ_PG_FLUSH` |
| `pager_return`, `pager_return_some` | flush, dirty pages returned to the pager | `MM_REQ_PG_FLUSH` with `pager_return`'s flag (dirty pages dropped unwritten, 0033) |
| `pager_offer_page` | `memory_object_data_supply`: the pager pushes a page unasked | **refused** (`EOPNOTSUPP`): 0033 has no pushed pages; its users (a few servers prefetching) read through `mm` instead |
| `pager_change_attributes` | `memory_object_change_attributes` | accepted, no effect (as `pager_create`'s attributes) |
| `pager_get_error` | per-page write errors kept for later | kept: a `PG_WRITE` refused is counted by `mm` and libpager keeps its own record |
| `pager_memcpy (pager, memobj, offset, other, *size, prot)` | maps the object into the server's own space (`vm_map`) and copies through the window: **how libdiskfs reads and writes file data** (`rdwr-internal.c`) | the same, through `MM_REQ_MAP_FILE` on the server's own pager capability: the server faults on its own file, `mm`'s helper asks the same server. See *Recursion* |
| `pager_shutdown` | the object terminated | the port destroyed; `mm` sees the dead name (0033: its files dead) |

## Its internals (rewritten or gone)

`data-request.c`, `data-return.c` (306 lines: precious pages, kernel
copies, the write-request queue), `data-unlock.c`, `lock-object.c`,
`lock-completed.c`, `chg-compl.c`, `object-init.c`, `object-terminate.c`,
`mark-error.c`, `pagemap.c`, `clean.c`, `inhibit-term.c`, `stubs.c` and
`mig-decls.h` are the asynchronous memory-object protocol and its
bookkeeping: the three-party lifetime 0007 set aside. Under 0033 each
request is a synchronous Call answered once, so the request queue, the
precious-page and lock-completion states, and the init/terminate handshake
go; what is left is a demuxer from `PG_*` to the callbacks (with its
`dealloc` of `pager_read_page`'s buffer), the per-page error record, and
the sync/flush/return calls to `mm`. The 36 `memory_object_*`/`vm_*` uses
in `pager-memcpy.c` stay as `vm_map` (glibc's, onto `MM_REQ_MAP_FILE`:
step 7).

## Recursion: a page-in that faults into its own server

ext2fs pages a file in through `file_pager_read_page` -> `ext2_getblk`,
which reads block maps through `disk_cache_block_ref`: a mapping of the
disk image that ext2fs's *disk pager* backs (`libdiskfs/disk-pager.c`
maps it; `store_read` underneath). And libdiskfs serves `io_read` and
`io_write` through `pager_memcpy`, a mapping of the file's own pager.
So one page-in can fault on another of the same server's objects, while a
helper of `mm`'s is already waiting on that server. Under 0033's first
rule (at most one helper busy a server) that deadlocks; the owner amended
it (2026-11-24): **one helper busy a file, at most 3 of the 4 a server**.
The depth seen here is two (a file, then the disk image); a third level
(the disk image faulting into a store server that maps too) would be
another server, and has a helper of its own to take. Step 6's stress test
gets a pager whose page-in faults on a second object of its own.

## Step 7, from this

- Joist's files over the Hurd's in `hurd/joist/libpager/` (as libtrivfs
  and libports have): a new `demuxer.c` serving `PG_*` through libports'
  pool, the sync/flush/return calls as `MM_REQ_PG_*`, `pager_offer_page`
  refused, attributes ignored, the rest of the protocol files dropped from
  the build; the users' callbacks and `pager.h` unchanged.
- `PG_READ`'s reply gains the `write_lock` flag; `PG_WRITE` carries the
  size `mm` knew (0033).
- glibc's `vm_map` of a memory object (`io_map`'s result) becomes
  `MM_REQ_MAP_FILE`, which `pager_memcpy` and `mmap` both use.
