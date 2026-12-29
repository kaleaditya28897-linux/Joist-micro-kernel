# Testbeds

**Since 2026-10-14 everything runs on the P53** (below), a machine kept for
this project alone; the Proxmox hosts run none of it any more, but for one
container on pve1 for CBMC proofs too large for the P53's VM (below, since
2026-11-21). The sections
after it describe the Proxmox VMs the P53 replaced, kept for the record:
the toolchain table of VM 113 still describes the build VM, whose disk was
moved, not rebuilt.

## The P53 (`p53void`, <tailnet-address>)

A Lenovo ThinkPad P53 running Void Linux, used as a server for this project
only.

| | |
|---|---|
| CPU | Intel Core i7-9850H (Coffee Lake), 6 cores, 12 threads (host CPUs 0-5 the first thread of each core, 6-11 the second); microcode 0x100; KVM with nested virtualisation on |
| Memory, disk | 15 GB; 465 GB NVMe (ext4 on `/`) |
| Software | Void's QEMU 11.1.2 (with its SeaBIOS and OVMF images), socat; runit |
| Access | `ssh p53` (user `user`, in group `kvm`); root by key for administration |
| Layout | `/srv/joist/vms/<vm>/` (disk, `run.sh`, console and monitor sockets), `/srv/joist/test/` (the test VM's runs), `/srv/joist/archive/`, `/srv/joist/iso/` |

Three uses, each from `tools/p53/` in the repository:

**The build VM, `joist-dev2`** (`tools/p53/joist-dev2.sh`, run as the runit
service `joist-dev2`, `tools/p53/sv/`; started at boot; `sv down` asks the
guest to power off). The disk of Proxmox VM 114, moved: Debian 13.7 with
the toolchain listed under VM 113 and 114 below, unchanged. 8 virtual CPUs,
9 GB (8 until 2026-10-29, 12 until 2026-12-29) and a balloon with free-page
reporting, so the P53 gets back what the guest frees (the script says why);
QEMU's user-mode network with the guest's SSH on the P53's loopback
port 2222, reached as `ssh joist-dev2` (an alias that jumps through the
P53); `tools/dev/remote.sh` uses it. KVM works inside it (for the
self-tests that need a real CPU).

**Booting Joist on the real CPU** (`tools/p53/boot.sh ISO bios|uefi TIMEOUT
LOG`; `P53=1 make selftest`, `make p53-test`): what VM 112 was. QEMU is run
on the P53 directly, 4 virtual CPUs, each pinned to one host CPU (2, 3, 4,
5: four cores, whose second threads nothing of ours is pinned to), 256 MB,
SeaBIOS or OVMF. Its exit status is QEMU's own, no longer rebuilt from the
log; the script still requires the kernel's `joist: finish code` line
before it trusts a status, since QEMU failing to start is also status 1.
For benchmarks the build VM is to be idle.

**Benchmark CPUs** (since 2026-10-15). Host CPUs 2-5, where test boots are
pinned, are kept for them:

- the `performance` cpufreq governor on CPUs 2-5 (the others stay on
  `powersave`);
- every host interrupt that can be moved steered to CPUs 0, 1, 6 and 7
  (`/proc/irq/default_smp_affinity` = `c3`). The NVMe driver's per-CPU
  queue interrupts can't be moved, and stay;
- the build VM pinned to CPUs 0, 1 and 6-11, all its threads
  (`tools/p53/joist-dev2.sh` starts QEMU under `taskset`): never on the
  benchmark CPUs. For each test boot `tools/p53/boot.sh` moves it to 0, 1,
  6 and 7, off the benchmark cores' second threads (8-11), and back after
  (since 2026-10-17; from 2026-10-15 it was on 0, 1, 6 and 7 all the time,
  two cores, too few for the kernel check's emulated 4-CPU self-test,
  `smp4-smp`, which then failed every time);
- every other host process there too, now and to come (init's own
  affinity is inherited), and the kernel's unbound work queues
  (`/sys/devices/virtual/workqueue/cpumask` = `c3`). Per-CPU memory
  statistics are updated every 120 s, not every second
  (`vm.stat_interval`). Only per-CPU kernel threads still run on 2-5;
- in a test boot itself (`tools/p53/boot.sh`), only the four virtual CPUs
  run on 2-5. QEMU starts on 0, 1, 6, 7, so its main loop, serial and
  housekeeping threads stay there, and the guest's RAM is the same host
  pages every boot, zeroed (a file in `/dev/shm`). Where the host put a
  guest's RAM set the cost of moving the kernel lock between cores for a
  whole boot (*Step 10: the contended line*). 2 MiB hugepages were tried
  instead, and were no better.

The host settings are made at boot by lines appended to the P53's
`/etc/rc.local` (`tools/p53/rc.local-bench`; the previous file is
`/etc/rc.local.before-bench`). Why, measured
(`docs/phase3-data/README.md`, *Step 10: the benchmark CPUs*): under
`powersave` the IPC benchmark's first measurement sometimes ran on a CPU
still slow from idle (a do-nothing call's 99th percentile 736-740 in 2 runs
of 10, against 572), and host interrupts put bursts into the 99th
percentiles (a server with its own context: 24 448 in one run against
19 700). With both changes, 20 runs gave 0.7 % and 2.6 % spreads there.
The build VM has 8 host threads instead of 12 (4 during a test boot), so
builds are a little slower; that is the price.

**The GNU/Hurd testbed** (`tools/p53/joist-hurd-amd64.sh`, run by hand): the
disk of Proxmox VM 111, moved; AHCI disk and e1000 network as there, same
MAC; SSH on loopback port 2223 (`ssh joist-amd64`). See *GNU/Hurd
testbeds* below for what is in it.

**Archive:** `/srv/joist/archive/joist-dev-vm113.qcow2`, the disk of the
first build VM (VM 113 on pve1), kept but not set up to run: it boots
(checked 2026-10-14), with `-machine q35,smm=off`.

**Found in moving (2026-10-14).** On this machine, under KVM, SeaBIOS with
SMM emulation resets a guest at the moment GRUB hands over to its kernel:
Linux and Hurd alike, any CPU model, SeaBIOS from Void or from Proxmox
(byte for byte the same). Without SMM (`-machine ...,smm=off`) they boot,
and so does UEFI. Joist's own BIOS boot (Limine) is not affected. So the
Hurd VM runs with `smm=off` and the build VM boots by UEFI; why the P53's
KVM does this was not pursued (the host's microcode is reported as old).

**The move** (2026-10-14): each disk exported on its Proxmox host with
`qemu-img convert -O qcow2 -c` (the VMs stopped; joist-dev shut down for
it), copied, and checked by SHA-256 at both ends and `qemu-img check`;
then each booted on the P53.

| Disk | From | SHA-256 of the copy |
|---|---|---|
| `vms/joist-dev2/disk.qcow2` | pvehome VM 114 | `3ff8f439aea09337ba57cf7273d3c4062ab4a1f2e46a9b319821c5e26d2e9695` |
| `vms/joist-hurd-amd64/disk.qcow2` | pvehome VM 111 | `4b943c1377cc3aca6b4069d34ba0f8574ffd1f3b5af59f534883369012badb78` |
| `archive/joist-dev-vm113.qcow2` | pve1 VM 113 | `e0ab906805061874579d08920aaca0fa8abe6c5f9beb8ae9bf58d9808be96e5e` |

VM 112 had no disk: it was only a configuration, which `tools/p53/boot.sh`
replaces. The Proxmox VMs 111, 112, 113 and 114 were then deleted.

## `joist-cbmc`: CBMC on pve1 (container 100, since 2026-11-21)

A Proxmox container on pve1 (Xeon E5-2670, 16 threads, 31 GB), made at the
owner's suggestion for CBMC proofs that need more memory than joist-dev2's
9 GB (11 at the time) or the laptop's 23 GB (Phase 6's operations 31-33).

| | |
|---|---|
| Kind | unprivileged LXC, `nesting=1` (Debian 13's systemd asks for it); no guest kernel |
| OS | Debian 13.6 (Proxmox's `debian-13-standard_13.6-1` template, checksum verified by `pveam`) |
| Resources | 26 GB memory, no swap; 12 cores; 32 GB on `local-zfs` |
| Tools | `gcc` 14.2 and `make` from Debian; CBMC 6.11.0: joist-dev2's `/opt/cbmc-6.11.0`, copied, so proofs run on the same build (it preprocesses with `gcc` against Debian's glibc headers, as joist-dev2's does) |
| Address | <lan-address> on pve1's LAN (DHCP); reached as `ssh -J root@pve1 root@<lan-address>`, or `pct exec 100` on pve1 |
| Tree | `/root/joist` (an rsync of the working tree, no `.git`); `make -C model cbmc CBMC_OPS=...` |
| Not for | boot tests (no QEMU/KVM in a container) |

# The Proxmox VMs, until 2026-10-14

## VM 113: `joist-dev`, the build and test VM (pve1; disk archived on the P53)

Created 2026-10-09, when the workstation moved from Void (glibc) to Alpine
(musl): Alpine has clang 21 but its sanitizer runtimes and `scan-build` only
for clang 22, and no CBMC, while decision 0002 pins clang 21. Rather than
change the pin or the workstation, the toolchain lives in a Debian VM; the
workstation only edits, commits and pushes.

| | |
|---|---|
| Host | pve1 (cluster `kale-cluster` with pve2): Xeon E5-2670 (Sandy Bridge), 16 threads, 31 GB, ZFS |
| VM | VMID **113**, `joist-dev`; q35, `cpu host` (nested KVM: `/dev/kvm` works inside), 12 vCPUs, 16 GB, 60 GB on `local-zfs`, `onboot 1` |
| OS | Debian 13.7 from the official `debian-13-genericcloud-amd64.qcow2` (SHA-512 checked against Debian's `SHA512SUMS`), cloud-init user `user` with the workstation's key |
| Address | <lan-address> on pve1's LAN (DHCP lease); reached as `ssh joist-dev`, jumping through `root@pve1` (<pve1-address>) |

Toolchain, each pinned to what the project used before:

| Tool | Version | Source, verification |
|---|---|---|
| clang, LLD, clang-tidy, clang-format, `scan-build`, LLVM tools, sanitizer and libFuzzer runtimes | **21.1.8** | apt.llvm.org `llvm-toolchain-trixie-21`, key fingerprint `6084 F3CF 814B 57C1 CF12 EFD5 15CF 4D18 AF4F 7421`; `clang`, `ld.lld` etc. linked in `/usr/local/bin` |
| Limine | **12.9.2** | GitHub release `limine-binary.tar.xz`, SHA-256 `07d01fd0139f76afd510d9a8d7805af730ef7f6a55eb5cf23500f132283829de`, signature good from Mintsuki, key `05D2 9860 D0A0 668A AEFB 9D69 1F3C 021B ECA2 3821`; files in `/usr/local/share/limine` (linked as `/usr/share/limine`), the tool built with clang 21 |
| CBMC | **6.11.0** | `ubuntu-24.04-cbmc-6.11.0-Linux.deb`, SHA-256 as in `docs/phase1-plan.md` |
| TLA+ tools | **v1.7.4** (TLC 2.19) | `tla2tools.jar`, SHA-256 as in `docs/phase1-plan.md`; `/usr/local/bin/tlc` wraps it |
| QEMU | 10.0.13 | Debian `1:10.0.13+ds-0+deb13u1` (the workstation had 11.1.1; the kernel's tests don't depend on the difference) |
| OVMF, xorriso, gdb, OpenJDK | 2025.02, 1.5.6, 16.3, 21.0.12 | Debian `2025.02-8+deb13u1`, `1.5.6-1.2+b1`, `16.3-1`, `21.0.12.1+1-1~deb13u1` |

**How it's used:** `tools/dev/remote.sh 'command'` copies the working tree as
it is (uncommitted edits included; `.git` and build directories excluded,
so builds there stay incremental) to `~/joist` on the VM and runs the
command there, e.g. `tools/dev/remote.sh 'make -C model check'`. The first
run there of `make check` in `model/` and in `kernel/` passed in full
(2026-10-09, 21 minutes for both). `make mutate` runs its mutations in
parallel there (`MUTATE_JOBS`, default all CPUs): all 80 in 13 minutes,
against about an hour one at a time on the workstation.


## VM 114: `joist-dev2`, the build and test VM on pvehome (moved to the P53)

Created 2026-10-13, when pve1 went out of service (and VM 113 with it). The
same recipe as VM 113, on the host that also runs VM 112; `tools/dev/remote.sh`
uses it by default from that date (`JOIST_DEV=joist-dev` goes back).

| | |
|---|---|
| Host | pvehome: Intel Core i5-14400, 16 threads, 15 GB, LVM-thin |
| VM | VMID **114**, `joist-dev2`; q35, `cpu host` (`/dev/kvm` works inside: the self-tests that need a real CPU's PCID, and the benchmark gate, run under it), 10 vCPUs, **affinity host CPUs 0, 1, 10-15** (one P-core and the E-cores: off VM 112's four P-cores and their sibling threads), 8 GB, 40 GB on `local-lvm`, `onboot 0` |
| OS | Debian 13.7 from `debian-13-genericcloud-amd64.qcow2`, checked against Debian's `SHA512SUMS` (SHA-512 begins `f46f0671a6e5bdec5291ab8972bae2f1`); cloud-init user `user` with the workstation's key |
| Address | DHCP on pvehome's LAN; reached as `ssh joist-dev2` by its link-local address, which follows from its MAC and doesn't change (`fe80::<link-local>%vmbr0`), jumping through `root@pvehome` (<pvehome-address>) |

Toolchain: the same versions from the same sources as VM 113's table
above, each verified the same way: clang and LLD 21.1.8 (apt.llvm.org, the
same key fingerprint), Limine 12.9.2 (`limine-binary.tar.xz`, the same
SHA-256), CBMC 6.11.0 and `tla2tools.jar` v1.7.4 (the SHA-256 values of
`docs/phase1-plan.md`), QEMU 10.0.13, xorriso 1.5.6, OpenJDK 21.0.12; and
Debian's `gcc` 14.2.0, which CBMC runs as its preprocessor (missing until
2026-10-13: `docs/phase3-plan.md`, *Correction*).

**It shares a host with VM 112**, and so do the host's own services
(containers among them). What that does to timings on VM 112, and what is
done about it (all found at Phase 3 steps 7 and 8, 2026-10-13):

- A virtual CPU of VM 112 losing its host CPU for about a millisecond while
  this VM was busy: this VM is now kept off VM 112's cores (the affinity
  above), and benchmarks are run with it idle.
- Proxmox pins VM 112 as a whole to its four CPUs; `tools/pve/boot.sh` now
  also puts each virtual CPU on one of them, in order.
- The CPU's clock moves between turbo steps (4.6 to 3.4 GHz seen) while
  the time stamp counter runs at a fixed rate, so the same work takes 30 %
  more or fewer counts from one run to the next. The benchmark measures in
  CPU cycles against a ruler of its own (`user/ipcbench`).
- For the first few tenths of a second after VM 112 starts, measurements
  come out up to half as slow again in some runs; the benchmark waits a
  second first.
- Short stretches when everything is a quarter slower; the benchmark
  reports the median of twenty segments, and the worst segment beside it.

## VM 112: the Joist kernel test VM (replaced by `tools/p53/boot.sh`)

Created 2026-10-06. It boots Joist ISOs under Proxmox's own QEMU, on a real
Intel CPU through KVM, so tests run there on the hardware's behaviour rather
than QEMU's emulation (TCG), which is what the local tests use.

| | |
|---|---|
| Proxmox VMID | **112**, name `joist-kernel` |
| Host CPU | Intel Core i5-14400: 6 P-cores (host CPUs 0–11, two threads each) and 4 E-cores (12–15) |
| VM | q35, `cpu host`, **4 cores pinned to host CPUs 2, 4, 6, 8** (four distinct P-cores; none on an E-core, host CPU 0 left to Proxmox), 256 MB, no disk, no network, `onboot 0` |
| Firmware | set per run: SeaBIOS or OVMF (no EFI disk, so no Secure Boot keys) |
| Extra QEMU arguments | `-chardev file,id=joistlog,path=/root/joist-test/serial.log -device isa-serial,chardev=joistlog -device isa-debug-exit,iobase=0xf4,iosize=0x04 -no-reboot` |

**How it's driven:** `tools/pve/boot.sh ISO bios|uefi TIMEOUT LOG` copies the
ISO to `local:iso/joist-test-112.iso`, sets the firmware, starts the VM under
a lock (`/root/joist-test/lock`, one run at a time), waits for it to stop,
and fetches the serial log. Proxmox doesn't pass on QEMU's exit status, so
the kernel prints `joist: finish code N` and the script rebuilds the status
from it, as `isa-debug-exit` would give it. `make pve-test`, `PVE=1 make
selftest` and `PVE=1 make fuzz-kernel` (in `kernel/`) use it.

The pinning is for the benchmarks (Phase 3): with a hybrid CPU, a vCPU that
migrates between a P-core and an E-core would make IPC timings bimodal.

# GNU/Hurd testbeds

| | VM 111 — `joist-hurd-amd64` | VM 110 — `joist-hurd` |
|---|---|---|
| Status | **live** | **destroyed 2026-09-24** |
| Architecture | **x86_64** — the target (§5.8) | i386 |
| Source | netinst install, ISO md5-verified | prebuilt image, build 20260314 |

## Access

```sh
ssh joist-amd64
```

Since 2026-10-14 the VM runs on the P53 (above), started by hand with
`/srv/joist/vms/joist-hurd-amd64/run.sh` as `user` there. Its SSH port is
on the P53's loopback; the alias in `~/.ssh/config` on the workstation
jumps through the P53:

```
Host joist-amd64
    HostName 127.0.0.1
    Port 2223
    User user
    HostKeyAlias joist-amd64
    ProxyJump p53
```

| | |
|---|---|
| Was | Proxmox VMID **111** on pvehome, name `joist-hurd-amd64` (until 2026-10-14) |
| Guest network | QEMU user-mode, the guest 10.0.2.15 behind the P53 |
| User | `user`, in `sudo` |
| Auth | the workstation's `id_ed25519.pub` is in `authorized_keys`; `sudo` needs the password |
| Console | its serial and monitor are Unix sockets in `/srv/joist/vms/joist-hurd-amd64/` (`socat - UNIX-CONNECT:...`) |
| Power off | it ignores ACPI power-off: `sudo halt` inside, or `quit` on its monitor after a `sync` |

## What it is

```
GNU debian-hurd 0.9 GNU-Mach 1.8+git20260805-up-amd64/Hurd-0.9 x86_64 GNU
Debian forky/sid · deb.debian.org/debian-ports sid + unreleased
4 GB RAM · 40 GB disk (37 GB root, ~34 GB free) · root device /dev/wd0s5
```

`/dev/wd0s5` is rumpdisk naming — storage goes through the userspace rump
driver, not an in-kernel one.

## VM configuration, and why

```
cores 2, memory 4096, cpu host, bios seabios, ostype other
sata0  local-lvm:vm-111-disk-0,cache=writeback,size=40G
sata1  none,media=cdrom          (installer ISO ejected after install)
net0   e1000=02:00:00:00:00:02,bridge=vmbr0
boot   order=sata0
```

**Both disk and CD-ROM must be SATA/AHCI, not IDE.** hurd-amd64 has no
in-kernel IDE driver. The trap is that SeaBIOS will happily *boot* an IDE
CD-ROM — BIOS INT13 needs no OS driver — and then the installer fails at
"Detect and mount installation media" with an error that points nowhere near
the real cause. Do not switch either device to virtio or IDE.

`onboot 0`: the VM does not start with the host. `qm start 111`.

## Tooling

Present: `rpctrace` (ships with the `hurd` package — the tool Phase 0 depends
on), `gcc`, `make`, `git`, `mig`, `dpkg-buildpackage`, `fakeroot`, `sudo`.

Installed 2026-09-30: **clang 21.1.8** (Debian `1:21.1.8-10`; VM 110 had `-13`),
`python3` 3.14.7, and the build-deps of `hello`, `glibc` and `hurd`. apt also
has `deb-src http://deb.debian.org/debian sid main` in
`/etc/apt/sources.list.d/debian-src.list`: debian-ports has no sources. The
build-deps did **not** move the system `hurd` package, which was already
0.9.git20260919-1, the version of the source trees.

Work directories: `~/trace` (rpctrace workloads) and `~/spike` (hurd, glibc
and gnumach sources, clang builds). Progress of the current run is in
`~/run-amd64.log`.

Note this was a netinst base system, far barer than VM 110's prebuilt image.
The installer set a root password rather than enabling sudo, so `sudo` had to
be installed from the console first — see *Gotchas*.

## Known limitations

1. **`nproc` reports 1** despite two assigned cores. GNU Mach is effectively
   uniprocessor, so nothing here parallelises and builds are slow: a full Hurd
   build took ~11 hours on the comparable i386 VM. Also worth noting against
   decision 0003, which assumes SMP from the design stage.
2. **DHCP, not static.** <lan-address> is a lease. Reserve it on the router
   before relying on the SSH alias.
3. **The Hurd console wedges on long injected keystroke lines.** Roughly 270
   characters mangled input on VM 110 and killed console input until a reset.
   Keep `qm monitor` + `sendkey` commands short; use SSH for real work.
4. **No backups.** The temporary snapshot `pre_trapcount_libc` (stage 15) was
   deleted on 2026-10-01; VM 111 has no snapshots. Also, `pbs-home` (CT 405) is stopped and unreachable, so nothing
   on this host is being backed up.

## Gotchas worth keeping

- **The Hurd does not build out-of-tree.** A separate build directory fails at
  once with `make[1]: *** libports: No such file or directory`. Copy the source
  tree and build in place.
- **Never pass `CFLAGS=` on the make command line.** `Makeconf` uses
  `CFLAGS +=`, and a command-line assignment overrides it wholesale, dropping
  `-std=gnu99` and breaking every compile. Append to `CC` instead:
  `make CC="gcc -Wtrampolines"`.
- **The Makefile's subdir lists use `\` continuations** — 19 libraries and 34
  programs, not the ~10 a first-line read suggests. `nfs` is in the source tree
  but not in `prog-subdirs`, so it never builds.
- **`su` cannot be driven by piping a password over SSH.** It calls `tcflush()`
  before prompting and discards anything sent early. Use the Proxmox console,
  where it gets a real tty.
- **`pkill -f "<pattern>"` over SSH can kill your own session** when the
  pattern appears in the remote command line you are running. Use `pgrep -x`.
  The same holds for `ps … | grep <pattern> | kill`: the remote `bash -c`
  carries the pattern too. It happened again on 2026-10-01 with
  `grep "…utils/rpctrace"`. Match on fields (`awk '$2 == "/hurd/ext2fs"'`) so
  the pattern can't match its own command line.
- **`pkill`/`pgrep` can hang outright** when a traced task is wedged: they
  query `proc` about every process. `ps -e -o pid,args` with a `timeout`, then
  `kill <pid>`, worked where `pkill -x rpctrace` hung.
- **A `ps` that times out prints nothing.** A watcher that reads "no output"
  as "process gone" will report a still-running process as finished (this
  happened once). Check `ps`'s exit status.
- **`bc` is not installed.** Use shell arithmetic on `date +%s`.
- **A tree-built rpctrace needs `-I /usr/share/msgids`.** Otherwise it looks
  under its configure prefix, prints msgid numbers, and the gsync patch never
  fires. The patched rpctrace is `~/spike/hurd-full-gcc/utils/rpctrace`; since
  2026-10-01 it carries both `rpctrace-gsync.patch` and
  `rpctrace-null-receive.patch` (sha256 `624567f6…`). The stage 14 traces were
  made with the gsync patch alone (`36da17aa…`).
- **Don't reuse a per-directory Hurd tree for a full build.** Dependency files
  from failed compiles name a bare `version.h`, and the top-level build then
  fails in seconds. Use a fresh copy (`tools/phase0/hurd-full.sh`).

## VM 110, retired

The i386 stopgap, used for all Phase 0 data collection because Debian publishes
a prebuilt bootable image only for `hurd-i386`. Destroyed on 2026-09-24 once the
trampoline cross-check finished. Its irreplaceable data is archived on pvehome:

| Archive | Contents |
|---|---|
| `/root/hurd-setup/archive/vm110-phase0.tgz` (11 MB) | the three `rpctrace` traces whose SHA-256 sums are the provenance for everything in `phase0-data/`, plus the spike logs, scripts and derived CSVs |
| `/root/hurd-setup/archive/vm110-trampolines.tgz` (123 KB) | `tramp-libs.log`, `tramp-progs.log`, `tramp.log` |

All three trace checksums were verified straight out of the tarball against
what `docs/phase0-data/README.md` records, before the VM was destroyed.

**The archives are on pvehome only, and pvehome has no working backup.** If
they matter, copy them somewhere else.

## Next steps

1. ~~Re-run the `rpctrace` workloads here, on x86_64.~~ Done 2026-09-30; see
   `phase0-data/README.md` stage 8 and decision 0010's amendment. Raw traces
   are in `~user/trace/`; don't delete them, since stage 8's checksums refer
   to them.
2. ~~Install clang~~ and ~~finish decision 0002's glibc build~~. Done
   2026-09-30: libc pass complete, libm pass stopped because of a clang
   frontend hang (`phase0-data/README.md` stage 9). Checked 2026-10-01: the hang
   is clang *on the Hurd* (stage 10). It does not reproduce on Linux, so build
   glibc on a Linux host, cross to the Hurd. clang 19 and 22 are now installed
   alongside 21 on VM 111.
4. ~~Clang builds of GNU Mach, the Hurd and MIG output~~. Done 2026-10-01; see
   `docs/clang-inventory.md`. Work trees on the VM: `~/spike/hurd-clang-21`,
   `~/spike/hurd-gcc` (in-tree copies), and GNU Mach's `build-clang-21` and
   `build-gcc`.
5. ~~GCC builds of the Hurd, GNU Mach and glibc from source~~. Done 2026-10-01,
   all clean (`phase0-data/README.md` stage 13). Full Hurd build:
   `~/spike/hurd-full-gcc`; glibc: `~/spike/glibc-2.43/build-gcc`.
3. ~~Replace `nested.py`~~. Done 2026-09-30: v2 finds all 80 trampolines and
   298 nested functions (was 252). See `phase0-data/README.md` stage 7.
