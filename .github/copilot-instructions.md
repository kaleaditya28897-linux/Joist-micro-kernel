# Copilot instructions for Joist

This repo is a from-scratch C microkernel for the GNU Hurd. The design document `joist-microkernel-plan.md` is the source of truth; `docs/decisions/README.md` and the phase plans under `docs/` record the accepted architecture and milestones.

## Repository shape and source of truth

- `joist-microkernel-plan.md`: canonical design document and roadmap.
- `docs/decisions/`: accepted design journal (0000+). Treat changes as new superseding decisions, not edits to accepted entries.
- `kernel/`: freestanding x86_64 kernel; the code that boots, sets up memory, schedules threads, and implements the system-call / IPC object layer.
- `model/`: host-side semantic model, invariants, fuzzer, mutation tests, and proof artifacts for the object layer.
- `user/`: ring-3 test programs used as the root task and self-tests.
- `servers/`: userspace server layer (reincarnation server, data store, memory manager) for resilience and fault isolation.
- `mcp-server/`: a small C MCP server that exposes the plan as tools (`list_sections`, `get_section`, `get_phase`, `list_decisions`).

## Build, test, and lint commands

### Kernel workspace

```sh
cd kernel
make                 # host tests (plain build/test runner)
make check           # host tests under plain + ASan + UBSan + MSan + TSan, freestanding compile, clang-tidy, scan-build, BIOS+UEFI boot, and self-tests
make test            # alias for the plain host runner
./build/plain/run-tests <filter>
                    # run only tests whose names contain <filter>
make kernel          # build/joist.elf
make iso             # build/joist.iso (Limine/BIOS and UEFI)
make qemu-test       # boot the ISO headlessly and check the serial log (FIRMWARE=bios or uefi)
make selftest        # intentional fault/self-test cases for user tasks
make mutate          # the bug-injection set must fail the host tests
make tidy            # clang-tidy on the kernel sources
make scan            # scan-build over the kernel build
make format          # clang-format in place
make clean
```

A single focused kernel test is the harness binary itself:

```sh
cd kernel
./build/plain/run-tests ipc
# or any substring from a registered test name
```

### User-task / boot flows

```sh
cd kernel
make ROOT_TASK=root MODULES="pong ping" kernel
# or
make ROOT_TASK=smproot MODULES=worker iso
```

The root task and any extra modules are shipped from `user/` and are selected through `ROOT_TASK` and `MODULES`.

### MCP server

```sh
cd mcp-server
make              # clang by default
make CC=gcc       # GCC override, if needed
make test         # build then run the stdio smoke test
./joist-mcp /absolute/path/to/joist-microkernel-plan.md
```

### Lint/build conventions

- No CMake or meta-build layer: use plain Makefiles.
- Every Makefile guards `CC` with `ifeq ($(origin CC),default)` so the default is clang without overriding explicit `make CC=gcc`.
- Use the checked-in `.clang-format` and `.clang-tidy` instead of ad hoc formatting or local lint wrappers.
- Kernel build flags in `kernel/Makefile` stay strict: `-Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow`, with freestanding x86_64 flags for the kernel image.

## High-level architecture

This project is intentionally split across kernel, userspace servers, and Hurd reuse.

- `kernel/`: freestanding x86_64 kernel. The boot code, paging, interrupt/APIC setup, task/thread model, capability model, and IPC are here. The object layer is in `kernel/core/` and the ABI lives in `docs/abi.md` / `kernel/sys/`.
- `model/`: host-side semantic model that mirrors the object layer and contains invariants, property tests, mutation tests, libFuzzer coverage, TLA+, and CBMC proofs. It is the main place to check correctness of the object model before kernel changes are hardened in the kernel.
- `user/`: ring-3 programs used for boot and self-tests. These are the kernel’s root task and the fault/instrumentation programs used to validate the ABI and runtime behaviour.
- `servers/`: userspace resilience layer: reincarnation server, data store, and memory manager.
- `mcp-server/`: MCP query layer over the design plan; it is command-line tooling, not runtime kernel code.

The design intent is consistent across the repo: keep the kernel small and reliable, move policy and server-specific logic to userspace, and map the Hurd’s Mach concepts into a smaller native capability/IPC API rather than reimplementing Mach in the kernel.

## Key conventions specific to this repo

- `joist-microkernel-plan.md` is authoritative; if a design commitment changes, add a new decision in `docs/decisions/` rather than silently revising accepted text.
- Priority order is explicit: Reliability > Resilience > POSIX > Hurd reuse > Performance. Do not reopen this order while making design changes.
- Keep the kernel mach-shaped, not mach-implemented: map Hurd concepts into a small native capability/IPC API in userspace, not in the kernel.
- Kernel discipline is not optional: no dynamic allocation after boot, no recursion, no VLAs, and direct user pointers must go through `copy_from_user` / `copy_to_user`-style helpers.
- Every server should have a class (A/B/C), and reused RPCs are expected to be classified as idempotent or non-idempotent rather than inferred at runtime.
- Symbols and libraries use the `joist_` prefix and `libjoist*` naming; do not reintroduce the old “Sherpa” working name.
- The project is intentionally plain C and plain Makefiles. Prefer the repo’s existing build/test patterns over introducing new build tooling or ad hoc scripts.

## Good starting points for changes

Before touching behavior or interfaces, read:

- `joist-microkernel-plan.md`
- `docs/decisions/README.md`
- `kernel/README.md`
- `model/README.md`
- `docs/abi.md`

This keeps edits aligned with the project’s actual reliability and IPC design, not just the local file being changed.
