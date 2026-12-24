/* SPDX-License-Identifier: GPL-3.0-only */
/* execlay.h - what execstub builds for a program, worked out apart from the
 * calls that build it (Phase 7 step 7, the design's item 4), so that the
 * host can test it (test/): the file's first bytes checked by the kernel's
 * validator's rules (kernel/elf/elf.c, shared), each segment's memory (the
 * file's whole pages mapped, the page where its bytes end copied with its
 * rest zero, anonymous memory after), where the stack and the start-up
 * arrays go, and the start-up block's bytes, laid out as glibcroot lays out
 * the programs it starts (so glibc's hurdstartup.c reads both alike).
 * Nothing here calls anything or keeps anything. */
#ifndef JOIST_USER_EXECLAY_H
#define JOIST_USER_EXECLAY_H

#include <stddef.h>
#include <stdint.h>

#include "elf.h"

#define EXL_PAGE 4096u

/* The new program's memory. Its segments in [EXL_USER_LO, EXL_USER_HI);
 * the stack, 8 MiB of anonymous memory with nothing mapped below it, its
 * top the start-up block; the arrays past it, each in pages of its own
 * (glibc deallocates each). All below 4 GiB, where glibc's own mappings
 * begin. */
#define EXL_USER_LO    0x400000ull
#define EXL_STACK_HI   0xfe800000ull
#define EXL_STACK_SIZE 0x800000ull
#define EXL_STACK_LO   (EXL_STACK_HI - EXL_STACK_SIZE)
#define EXL_USER_HI    (EXL_STACK_LO - 0x800000ull) /* 8 MiB never mapped below the stack */
#define EXL_ARRAYS_VA  0xff000000ull

/* What a request may bring. */
#define EXL_ARGS_MAX   (128u * 1024u) /* bytes of arguments and environment together */
#define EXL_PORTS_MAX  1024u          /* init ports: a page of names */
#define EXL_INTS_MAX   1024u          /* init ints: a page */
#define EXL_DTABLE_MAX 8192u          /* descriptors: 8 pages of names */
#define EXL_HEAD       4096u          /* bytes of the file read for its headers */

enum { EXL_OK = 0, EXL_ENOEXEC, EXL_E2BIG, EXL_EINVAL };

/* Permissions as mm's requests take them (servers/mm/mm_proto.h's MM_W and
 * MM_X; execstub.c asserts they are these). */
#define EXL_W 1u
#define EXL_X 2u

/* The file's first HAVE bytes of SIZE (HAVE == SIZE, or EXL_HEAD if the
 * file is longer): EXL_OK with the image described and the address and
 * size of its program headers in the program's memory (they must lie in a
 * loaded segment's file bytes: glibc reads them for its TLS), or
 * EXL_ENOEXEC: not a static ELF program by the validator's rules, its
 * headers past the bytes read, a "#!" script, an interpreter asked for. */
int exl_head(const uint8_t *head, size_t have, uint64_t size, struct elf_image *img, uint64_t *phdr,
             uint64_t *phdrsz);

/* One segment's memory, in pages of the program and of the file. */
struct exl_seg {
    uint32_t perms;      /* EXL_W, EXL_X or neither */
    uint64_t file_va;    /* the file mapped: first page there, */
    uint64_t file_pages; /* how many (0: none), */
    uint64_t file_first; /* and the file's first page */
    uint64_t part_va;    /* the page where the file's bytes end: */
    uint64_t part_off;   /* read from this offset of the file, */
    uint32_t part_len;   /* this many bytes (0: no such page), the rest zero */
    uint64_t anon_va;    /* anonymous memory after: first page, */
    uint64_t anon_pages; /* how many (0: none) */
};
void exl_segment(const struct elf_segment *s, struct exl_seg *out);

/* A request's arrays in the program: where each goes and its pages (a null
 * address and no page for an empty one). EXL_EINVAL past the bounds. */
struct exl_arrays {
    uint64_t ports, ints, dtable;
    uint32_t ports_pages, ints_pages, dtable_pages;
};
int exl_arrays(uint32_t nports, uint32_t nints, uint32_t ndtable, struct exl_arrays *out);

/* The start-up block: argc, argv's pointers, a null, envp's, a null,
 * struct hurd_startup_data (12 words), then the strings; the stack pointer
 * at its start, on a 16-byte boundary, its end the stack's top. */
struct exl_start {
    const char *argv; /* the strings, each ended by a NUL */
    size_t argv_len;
    const char *envp;
    size_t envp_len;
    uint32_t nports, nints, ndtable;
    struct exl_arrays arrays;
    uint64_t phdr, phdrsz, entry;
};

/* The block's size in bytes for ST: EXL_OK and *BYTES (whole pages, the
 * block at their end) and the stack pointer; EXL_E2BIG if arguments and
 * environment are over EXL_ARGS_MAX together; EXL_EINVAL if either doesn't
 * end with a NUL. */
int exl_block_size(const struct exl_start *st, size_t *bytes, uint64_t *sp);

/* The block written to OUT[0, BYTES): the program's pages
 * [EXL_STACK_HI - BYTES, EXL_STACK_HI), BYTES and SP as exl_block_size
 * gave them. */
void exl_block(const struct exl_start *st, uint8_t *out, size_t bytes, uint64_t sp);

#endif
