/* SPDX-License-Identifier: GPL-3.0-only */
/* test_execlay.c - host test of execstub's layout (../execlay.c; Phase 7
 * step 7, the design's items 4 and 11): the validator on a header and a
 * size, on headers built to break each rule; a segment's memory against a
 * page-by-page model; the arrays; the start-up block read back as glibc's
 * hurdstartup.c reads it.
 *
 * usage: test-execlay [SEEDS] */
#include "../execlay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long checks, failed;
#define CHECK(c)                                                                       \
    do {                                                                               \
        checks++;                                                                      \
        if (!(c)) {                                                                    \
            failed++;                                                                  \
            if (failed <= 20) {                                                        \
                printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c);                  \
            }                                                                          \
        }                                                                              \
    } while (0)

static uint64_t rng_state = 1;
static uint64_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

/* ---- a file's head ---- */

static uint8_t head[EXL_HEAD];

static void w(uint8_t *p, unsigned n, uint64_t v)
{
    for (unsigned i = 0; i < n; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

static void set_ph(unsigned i, uint32_t type, uint32_t flags, uint64_t off, uint64_t va, uint64_t filesz,
                   uint64_t memsz)
{
    uint8_t *p = head + 64u + 56u * i;
    w(p, 4, type);
    w(p + 4, 4, flags);
    w(p + 8, 8, off);
    w(p + 16, 8, va);
    w(p + 24, 8, va);
    w(p + 32, 8, filesz);
    w(p + 40, 8, memsz);
    w(p + 48, 8, 0x1000);
}

#define PT_LOAD 1u
#define PT_DYNAMIC 2u
#define PT_INTERP 3u
#define PT_TLS 7u
#define PF_X 1u
#define PF_W 2u
#define PF_R 4u
#define FSIZE 0x9000ull /* the good file's size: longer than its head */

/* A static program as ld.lld links glibc's: headers and read-only data,
 * text, data with a TLS template and bss. */
static void good(void)
{
    memset(head, 0, sizeof head);
    memcpy(head, "\177ELF", 4);
    head[4] = 2; /* ELFCLASS64 */
    head[5] = 1; /* little-endian */
    head[6] = 1;
    w(head + 16, 2, 2);  /* ET_EXEC */
    w(head + 18, 2, 62); /* EM_X86_64 */
    w(head + 20, 4, 1);
    w(head + 24, 8, 0x401040); /* entry */
    w(head + 32, 8, 64);       /* phoff */
    w(head + 52, 2, 64);
    w(head + 54, 2, 56);
    w(head + 56, 2, 4); /* phnum */
    set_ph(0, PT_LOAD, PF_R, 0, 0x400000, 0x800, 0x800);
    set_ph(1, PT_LOAD, PF_R | PF_X, 0x1000, 0x401000, 0x3210, 0x3210);
    set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, 0x406800, 0x2100, 0x7000);
    set_ph(3, PT_TLS, PF_R, 0x5800, 0x406800, 0x40, 0x80);
}

static int try_head(size_t have, uint64_t size)
{
    struct elf_image img;
    uint64_t phdr = 0, phdrsz = 0;
    return exl_head(head, have, size, &img, &phdr, &phdrsz);
}

static int bad(void)
{
    return try_head(EXL_HEAD, FSIZE) == EXL_ENOEXEC;
}

static void test_head(void)
{
    struct elf_image img;
    uint64_t phdr = 0, phdrsz = 0;
    good();
    CHECK(exl_head(head, EXL_HEAD, FSIZE, &img, &phdr, &phdrsz) == EXL_OK);
    CHECK(img.entry == 0x401040 && img.nsegments == 3);
    CHECK(img.seg[2].vaddr == 0x406800 && img.seg[2].filesz == 0x2100 && img.seg[2].memsz == 0x7000);
    CHECK(phdr == 0x400040 && phdrsz == 4u * 56u);
    /* The size apart from the bytes read: the last segment's bytes are past
     * the head, and must be in the file. */
    CHECK(try_head(EXL_HEAD, 0x5800 + 0x2100) == EXL_OK);
    CHECK(try_head(EXL_HEAD, 0x5800 + 0x2100 - 1) == EXL_ENOEXEC);
    /* A file read whole when it is no longer than the head; never more
     * bytes than the file has, never fewer than its head. */
    CHECK(try_head(EXL_HEAD, EXL_HEAD) == EXL_ENOEXEC); /* (its segments' bytes are missing) */
    CHECK(try_head(EXL_HEAD + 1u, FSIZE) == EXL_ENOEXEC);
    CHECK(try_head(EXL_HEAD - 1u, FSIZE) == EXL_ENOEXEC);
    CHECK(try_head(0x200, FSIZE) == EXL_ENOEXEC);
    CHECK(try_head(0x200, 0x100) == EXL_ENOEXEC);
    CHECK(try_head(0, 0) == EXL_ENOEXEC);
    CHECK(try_head(1, 1) == EXL_ENOEXEC);
    CHECK(try_head(63, 63) == EXL_ENOEXEC);
    /* A small program, read whole. */
    good();
    w(head + 56, 2, 2);
    set_ph(0, PT_LOAD, PF_R | PF_X, 0, 0x400000, 0x300, 0x300);
    set_ph(1, PT_LOAD, PF_R | PF_W, 0x300, 0x401300, 0x80, 0x2000);
    w(head + 24, 8, 0x400200);
    CHECK(exl_head(head, 0x380, 0x380, &img, &phdr, &phdrsz) == EXL_OK && phdr == 0x400040 && phdrsz == 112);
    CHECK(try_head(0x37f, 0x37f) == EXL_ENOEXEC);

    /* Each rule broken. */
    good(), head[0] = 0;
    CHECK(bad());
    good(), head[4] = 1; /* ELFCLASS32 */
    CHECK(bad());
    good(), head[5] = 2; /* big-endian */
    CHECK(bad());
    good(), w(head + 16, 2, 3); /* ET_DYN */
    CHECK(bad());
    good(), w(head + 18, 2, 3); /* EM_386 */
    CHECK(bad());
    good(), w(head + 54, 2, 64); /* phentsize */
    CHECK(bad());
    good(), w(head + 56, 2, 0); /* no segment */
    CHECK(bad());
    good(), w(head + 56, 2, ELF_MAX_PHDRS + 1u);
    CHECK(bad());
    good(), set_ph(3, PT_INTERP, PF_R, 0x200, 0x400200, 0x1c, 0x1c); /* an interpreter asked for */
    CHECK(bad());
    good(), set_ph(3, PT_DYNAMIC, PF_R | PF_W, 0x5800, 0x406800, 0x100, 0x100);
    CHECK(bad());
    good(), set_ph(1, PT_LOAD, PF_R | PF_W | PF_X, 0x1000, 0x401000, 0x3210, 0x3210); /* W and X */
    CHECK(bad());
    good(), set_ph(1, PT_LOAD, PF_R | PF_X, 0x1000, 0x400000, 0x3210, 0x3210); /* overlap */
    CHECK(bad());
    good(), set_ph(1, PT_LOAD, PF_R | PF_X, 0x1000, 0x401000, 0x5810, 0x5810); /* overlap, the next one's page */
    CHECK(bad());
    good(), set_ph(0, PT_LOAD, PF_R, 0, 0x500000, 0x800, 0x800); /* not sorted */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, 0x406900, 0x2100, 0x7000); /* offset and address apart */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, 0x406800, 0x2100, 0x2000); /* more in the file than in memory */
    CHECK(bad());
    good(), set_ph(0, PT_LOAD, PF_R, 0, EXL_USER_LO - 0x1000, 0x800, 0x800); /* below the programs' memory */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, EXL_USER_HI - 0x800, 0x2100, 0x7000); /* into the gap below the stack */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, EXL_STACK_LO + 0x800, 0x2100, 0x7000); /* on the stack */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, EXL_ARRAYS_VA + 0x800, 0x2100, 0x7000); /* on the arrays */
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, 0x406800, 0x2100, EXL_USER_HI - 0x406800 + 1u);
    CHECK(bad());
    good(), set_ph(2, PT_LOAD, PF_R | PF_W, 0x5800, 0x406800, 0x2100, EXL_USER_HI - 0x406800); /* up to it: taken */
    CHECK(try_head(EXL_HEAD, FSIZE) == EXL_OK);
    good(), w(head + 24, 8, 0x406900); /* the entry in data */
    CHECK(bad());
    good(), w(head + 24, 8, 0x300000); /* in nothing */
    CHECK(bad());
    good(), set_ph(3, PT_TLS, PF_R, 0x5800, 0x406800, 0x40, 0x80), w(head + 56, 2, 5),
        set_ph(4, PT_TLS, PF_R, 0x5800, 0x406800, 0x40, 0x80); /* two TLS templates */
    CHECK(bad());
    good(), set_ph(3, PT_TLS, PF_R, 0x800, 0x300000, 0x40, 0x80); /* one in no segment */
    CHECK(bad());
    /* The program headers past the bytes read, and across their end. */
    good();
    memmove(head + EXL_HEAD - 4u * 56u, head + 64, 4u * 56u);
    w(head + 32, 8, EXL_HEAD - 4u * 56u);
    CHECK(try_head(EXL_HEAD, FSIZE) == EXL_ENOEXEC); /* (in no loaded segment's bytes) */
    w(head + 32, 8, EXL_HEAD - 4u * 56u + 8u);
    CHECK(bad());
    w(head + 32, 8, EXL_HEAD);
    CHECK(bad());
    w(head + 32, 8, FSIZE);
    CHECK(bad());
    w(head + 32, 8, ~0ull - 16u);
    CHECK(bad());
    /* The headers in no loaded segment: the program could not find them. */
    good(), set_ph(0, PT_LOAD, PF_R, 0, 0x400000, 64u + 4u * 56u - 1u, 0x800);
    CHECK(bad());
    good(), set_ph(0, PT_LOAD, PF_R, 0, 0x400000, 64u + 4u * 56u, 0x800);
    CHECK(try_head(EXL_HEAD, FSIZE) == EXL_OK);
    good(), set_ph(0, PT_LOAD, PF_R, 0x1000, 0x400000, 0x800, 0x800), set_ph(1, PT_LOAD, PF_R | PF_X, 0x2000, 0x401000, 0x3210, 0x3210);
    CHECK(bad());
    /* A script, with and without an interpreter's name; "#!" alone. */
    good(), memcpy(head, "#!/bin/sh\n", 10);
    CHECK(bad());
    CHECK(try_head(2, 2) == EXL_ENOEXEC);
    CHECK(try_head(10, 10) == EXL_ENOEXEC);
    /* Text that is no program. */
    memset(head, 'a', sizeof head);
    CHECK(bad());
    CHECK(try_head(100, 100) == EXL_ENOEXEC);
}

/* The program headers in the text segment's bytes (not the first): their
 * address is that segment's. */
static void test_head_phdr_place(void)
{
    static uint8_t big[EXL_HEAD];
    struct elf_image img;
    uint64_t phdr = 0, phdrsz = 0;
    good();
    memcpy(big, head, sizeof big);
    memmove(big + 0x800, big + 64, 4u * 56u);
    memset(big + 64, 0, 4u * 56u);
    w(big + 32, 8, 0x800);
    /* segment 0 now [0, 0x900) at 0x400000 */
    w(big + 0x800 + 32, 8, 0x900);
    w(big + 0x800 + 40, 8, 0x900);
    CHECK(exl_head(big, EXL_HEAD, FSIZE, &img, &phdr, &phdrsz) == EXL_OK && phdr == 0x400800 && phdrsz == 224);
    /* ... and in a segment whose offset isn't 0: the second's. */
    w(big + 0x800 + 32, 8, 0x400);
    w(big + 0x800 + 40, 8, 0x400);
    w(big + 0x800 + 56 + 8, 8, 0x400);
    w(big + 0x800 + 56 + 16, 8, 0x401400);
    w(big + 24, 8, 0x401800);
    CHECK(exl_head(big, EXL_HEAD, FSIZE, &img, &phdr, &phdrsz) == EXL_OK && phdr == 0x401800 && phdrsz == 224);
    /* Random bytes over a good head: never a crash, and a head taken is
     * one whose every segment is where programs go. */
    for (unsigned k = 0; k < 20000; k++) {
        good();
        unsigned n = 1u + (unsigned)(rng() % 3u);
        for (unsigned i = 0; i < n; i++) {
            head[rng() % (64u + 4u * 56u)] = (uint8_t)rng();
        }
        if (exl_head(head, EXL_HEAD, FSIZE, &img, &phdr, &phdrsz) == EXL_OK) {
            CHECK(img.nsegments >= 1 && img.nsegments <= ELF_MAX_SEGMENTS);
            for (uint32_t i = 0; i < img.nsegments; i++) {
                CHECK(img.seg[i].vaddr >= EXL_USER_LO && img.seg[i].vaddr + img.seg[i].memsz <= EXL_USER_HI);
                CHECK(img.seg[i].offset + img.seg[i].filesz <= FSIZE);
            }
            CHECK(phdr >= EXL_USER_LO && phdr + phdrsz <= EXL_USER_HI && phdrsz % 56u == 0 && phdrsz != 0);
        }
    }
}

/* ---- a segment ---- */

/* What page P of segment S is, by the design's words: 'f' the file's page
 * (*ARG its number), 'p' the page where the file's bytes end (*ARG how
 * many bytes it has of the file), 'a' anonymous. */
static int page_kind(const struct elf_segment *s, uint64_t p, uint64_t *arg)
{
    uint64_t lo = p * EXL_PAGE, hi = lo + EXL_PAGE, fend = s->vaddr + s->filesz;
    if (s->filesz == 0 || lo >= fend) {
        return 'a';
    }
    if (hi <= fend) {
        *arg = (s->offset - s->vaddr % EXL_PAGE) / EXL_PAGE + (p - s->vaddr / EXL_PAGE);
        return 'f';
    }
    *arg = fend - lo;
    return 'p';
}

static void check_segment(const struct elf_segment *s)
{
    struct exl_seg g;
    memset(&g, 0xa5, sizeof g);
    exl_segment(s, &g);
    uint64_t first = s->vaddr / EXL_PAGE, end = (s->vaddr + s->memsz + EXL_PAGE - 1u) / EXL_PAGE;
    CHECK(g.perms == ((s->flags & ELF_SEG_W ? EXL_W : 0u) | (s->flags & ELF_SEG_X ? EXL_X : 0u)));
    uint64_t nf = 0, np = 0, na = 0;
    for (uint64_t p = first; p < end; p++) {
        uint64_t arg = 0;
        int k = page_kind(s, p, &arg);
        int in_file = p >= g.file_va && p - g.file_va < g.file_pages;
        int in_part = g.part_len != 0 && p == g.part_va;
        int in_anon = p >= g.anon_va && p - g.anon_va < g.anon_pages;
        CHECK(in_file + in_part + in_anon == 1);
        if (k == 'f') {
            CHECK(in_file && g.file_first + (p - g.file_va) == arg);
            nf++;
        } else if (k == 'p') {
            CHECK(in_part && g.part_len == arg && g.part_len < EXL_PAGE);
            CHECK(g.part_off == s->offset + s->filesz - arg);
            np++;
        } else {
            CHECK(in_anon);
            na++;
        }
    }
    /* ... and nothing outside the segment's pages. */
    CHECK(g.file_pages == nf && (g.part_len != 0) == (np != 0) && np <= 1 && g.anon_pages == na);
    CHECK(nf == 0 || g.file_va == first);
    CHECK(na == 0 || g.anon_va + na == end);
}

static void test_segment(void)
{
    static const struct elf_segment d[] = {
        {0x400000, 0x800, 0, 0x800, ELF_SEG_R},                 /* part of one page */
        {0x401000, 0x3000, 0x1000, 0x3000, ELF_SEG_R | ELF_SEG_X}, /* whole pages only */
        {0x401000, 0x3210, 0x1000, 0x3210, ELF_SEG_R | ELF_SEG_X},
        {0x406800, 0x7000, 0x5800, 0x2100, ELF_SEG_R | ELF_SEG_W}, /* bytes before, bss after */
        {0x406800, 0x7000, 0x5800, 0x1800, ELF_SEG_R | ELF_SEG_W}, /* the file's bytes end on a page's end */
        {0x406800, 0x300, 0x5800, 0x100, ELF_SEG_R | ELF_SEG_W},   /* bss in the same page */
        {0x406800, 0x5000, 0x5800, 0, ELF_SEG_R | ELF_SEG_W},      /* bss only, not on a page's start */
        {0x407000, 0x5000, 0x6000, 0, ELF_SEG_R | ELF_SEG_W},
        {0x407000, 0x1, 0x6000, 0x1, ELF_SEG_R},
        {0x407fff, 0x1, 0x6fff, 0x1, ELF_SEG_R},                   /* a page's last byte: the whole page the file's */
        {0x407fff, 0x2, 0x6fff, 0x1, ELF_SEG_R | ELF_SEG_W},
        {0x407fff, 0x2, 0x6fff, 0x2, ELF_SEG_R | ELF_SEG_W},
        {0x407000, 0x1000, 0x6000, 0xfff, ELF_SEG_W},
        {0x407000, 0x1001, 0x6000, 0x1000, ELF_SEG_W},
        {0x407000, 0, 0x6000, 0, ELF_SEG_R},                       /* empty: nothing */
    };
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        check_segment(&d[i]);
    }
    struct exl_seg g;
    exl_segment(&d[3], &g);
    CHECK(g.perms == EXL_W && g.file_va == 0x406 && g.file_pages == 2 && g.file_first == 5 && g.part_va == 0x408 &&
          g.part_off == 0x7000 && g.part_len == 0x900 && g.anon_va == 0x409 && g.anon_pages == 5);
    exl_segment(&d[2], &g);
    CHECK(g.perms == EXL_X && g.file_pages == 3 && g.part_va == 0x404 && g.part_len == 0x210 && g.anon_pages == 0);
    exl_segment(&d[6], &g);
    CHECK(g.file_pages == 0 && g.part_len == 0 && g.anon_va == 0x406 && g.anon_pages == 6);
    exl_segment(&d[14], &g);
    CHECK(g.file_pages == 0 && g.part_len == 0 && g.anon_pages == 0);
    exl_segment(&d[0], &g);
    CHECK(g.perms == 0);
}

static void test_segment_random(unsigned seeds)
{
    for (unsigned k = 0; k < seeds * 500u; k++) {
        struct elf_segment s;
        uint64_t lead = rng() % 4u == 0 ? 0 : rng() % EXL_PAGE;
        s.vaddr = EXL_USER_LO + (rng() % 64u) * EXL_PAGE + lead;
        s.offset = (rng() % 64u) * EXL_PAGE + lead;
        s.memsz = rng() % 3u == 0 ? (rng() % 8u) * EXL_PAGE : rng() % (8u * EXL_PAGE);
        if (rng() % 8u == 0 && lead != 0) {
            s.memsz = EXL_PAGE - lead + (rng() % 3u) * EXL_PAGE; /* ends on a page's end */
        }
        s.filesz = rng() % 4u == 0 ? s.memsz : rng() % 4u == 0 ? 0 : s.memsz == 0 ? 0 : rng() % (s.memsz + 1u);
        if (rng() % 8u == 0 && s.memsz > EXL_PAGE) {
            s.filesz = (s.memsz - lead) / EXL_PAGE * EXL_PAGE - lead % EXL_PAGE; /* about a page's end */
            if (s.filesz > s.memsz) {
                s.filesz = s.memsz;
            }
        }
        s.flags = (uint32_t)(rng() % 8u);
        check_segment(&s);
    }
}

/* ---- the arrays ---- */

static void test_arrays(void)
{
    struct exl_arrays a;
    CHECK(exl_arrays(6, 5, 3, &a) == EXL_OK);
    CHECK(a.ports == EXL_ARRAYS_VA && a.ports_pages == 1 && a.ints == EXL_ARRAYS_VA + EXL_PAGE && a.ints_pages == 1 &&
          a.dtable == EXL_ARRAYS_VA + 2u * EXL_PAGE && a.dtable_pages == 1);
    CHECK(exl_arrays(0, 0, 0, &a) == EXL_OK);
    CHECK(a.ports == 0 && a.ints == 0 && a.dtable == 0 && a.ports_pages + a.ints_pages + a.dtable_pages == 0);
    CHECK(exl_arrays(0, 5, 0, &a) == EXL_OK && a.ints == EXL_ARRAYS_VA && a.ports == 0 && a.dtable == 0);
    CHECK(exl_arrays(EXL_PORTS_MAX, EXL_INTS_MAX, EXL_DTABLE_MAX, &a) == EXL_OK);
    CHECK(a.ports_pages == 1 && a.ints_pages == 1 && a.dtable_pages == 8 &&
          a.dtable + 8u * EXL_PAGE <= 0x100000000ull);
    CHECK(exl_arrays(1, 1, 1024, &a) == EXL_OK && a.dtable_pages == 1);
    CHECK(exl_arrays(1, 1, 1025, &a) == EXL_OK && a.dtable_pages == 2);
    CHECK(exl_arrays(EXL_PORTS_MAX + 1u, 0, 0, &a) == EXL_EINVAL);
    CHECK(exl_arrays(0, EXL_INTS_MAX + 1u, 0, &a) == EXL_EINVAL);
    CHECK(exl_arrays(0, 0, EXL_DTABLE_MAX + 1u, &a) == EXL_EINVAL);
    CHECK(exl_arrays(~0u, 0, 0, &a) == EXL_EINVAL && exl_arrays(0, ~0u, 0, &a) == EXL_EINVAL &&
          exl_arrays(0, 0, ~0u, &a) == EXL_EINVAL);
    for (unsigned k = 0; k < 2000; k++) {
        uint32_t np = (uint32_t)(rng() % (EXL_PORTS_MAX + 1u)), ni = (uint32_t)(rng() % (EXL_INTS_MAX + 1u)),
                 nd = (uint32_t)(rng() % (EXL_DTABLE_MAX + 1u));
        CHECK(exl_arrays(np, ni, nd, &a) == EXL_OK);
        /* Each holds its elements, in whole pages of its own, in order,
         * above the stack and below 4 GiB. */
        uint64_t at = EXL_ARRAYS_VA;
        const uint64_t va[3] = {a.ports, a.ints, a.dtable};
        const uint32_t pg[3] = {a.ports_pages, a.ints_pages, a.dtable_pages}, n[3] = {np, ni, nd};
        for (unsigned i = 0; i < 3; i++) {
            CHECK((uint64_t)pg[i] * EXL_PAGE >= (uint64_t)n[i] * 4u && (uint64_t)pg[i] * EXL_PAGE < (uint64_t)n[i] * 4u + EXL_PAGE);
            CHECK(n[i] == 0 ? va[i] == 0 : va[i] == at);
            at += (uint64_t)pg[i] * EXL_PAGE;
        }
        CHECK(at <= 0x100000000ull && EXL_ARRAYS_VA >= EXL_STACK_HI);
    }
}

/* ---- the start-up block ---- */

static uint8_t *blk;
static size_t blk_bytes;

/* The program's memory at VA, N bytes: in the block, or NULL. */
static const uint8_t *mem(uint64_t va, uint64_t n)
{
    uint64_t base = EXL_STACK_HI - blk_bytes;
    if (va < base || va > EXL_STACK_HI || n > EXL_STACK_HI - va) {
        return NULL;
    }
    return blk + (va - base);
}

static uint64_t rd(uint64_t va, int *ok)
{
    const uint8_t *p = mem(va, 8);
    if (p == NULL) {
        *ok = 0;
        return 0;
    }
    uint64_t v = 0;
    for (unsigned i = 8; i > 0; i--) {
        v = v << 8 | p[i - 1u];
    }
    return v;
}

/* The strings the pointers from AT on name (until a null), against S[0, N):
 * the address past the null, or 0. */
static uint64_t strings(uint64_t at, const char *s, size_t n, uint64_t *prev_end)
{
    int ok = 1;
    size_t i = 0;
    for (;;) {
        uint64_t p = rd(at, &ok);
        at += 8;
        if (!ok) {
            return 0;
        }
        if (p == 0) {
            break;
        }
        if (i >= n) {
            return 0; /* more pointers than strings */
        }
        size_t len = strlen(s + i) + 1u;
        const uint8_t *q = mem(p, len);
        if (q == NULL || memcmp(q, s + i, len) != 0 || p < *prev_end) {
            return 0;
        }
        *prev_end = p + len;
        i += len;
    }
    return i == n ? at : 0;
}

static int check_block(const struct exl_start *st)
{
    size_t bytes = 0;
    uint64_t sp = 0;
    int r = exl_block_size(st, &bytes, &sp);
    if (r != EXL_OK) {
        return r;
    }
    CHECK(bytes % EXL_PAGE == 0 && bytes != 0 && bytes <= EXL_STACK_SIZE / 2u);
    CHECK(sp % 16u == 0 && sp >= EXL_STACK_HI - bytes && sp < EXL_STACK_HI - bytes + EXL_PAGE);
    /* Guard bytes on both sides: nothing is written outside. */
    uint8_t *raw = malloc(bytes + 64u);
    memset(raw, 0x5a, bytes + 64u);
    blk = raw + 32;
    blk_bytes = bytes;
    exl_block(st, blk, bytes, sp);
    int guards = 1;
    for (unsigned i = 0; i < 32; i++) {
        guards &= raw[i] == 0x5a && raw[32u + bytes + i] == 0x5a;
    }
    CHECK(guards);
    /* Below the stack pointer the pages are zero (the stack's). */
    int zero = 1;
    for (uint64_t a = EXL_STACK_HI - bytes; a < sp; a++) {
        zero &= *mem(a, 1) == 0;
    }
    CHECK(zero);
    /* As hurdstartup.c: argc, argv, a null, envp, a null, the data. */
    int ok = 1;
    uint64_t argc = rd(sp, &ok);
    uint64_t n = 0;
    for (size_t i = 0; i < st->argv_len; i++) {
        n += st->argv[i] == '\0';
    }
    CHECK(ok && argc == n);
    uint64_t str_end = 0;
    uint64_t envp = strings(sp + 8u, st->argv, st->argv_len, &str_end);
    CHECK(envp != 0 && envp == sp + 8u * (2u + argc));
    uint64_t d = envp != 0 ? strings(envp, st->envp, st->envp_len, &str_end) : 0;
    CHECK(d != 0);
    if (d != 0) {
        const uint64_t want[12] = {0,          st->arrays.dtable, st->ndtable, st->arrays.ports, st->nports,
                                   st->arrays.ints, st->nints,        EXL_STACK_LO, EXL_STACK_SIZE,   st->phdr,
                                   st->phdrsz, st->entry};
        for (unsigned i = 0; i < 12; i++) {
            CHECK(rd(d + 8u * i, &ok) == want[i] && ok);
        }
        /* The strings after the words, none over them. */
        uint64_t first = EXL_STACK_HI - st->argv_len - st->envp_len;
        CHECK(d + 96u <= first);
        CHECK(str_end == 0 || str_end == EXL_STACK_HI);
    }
    free(raw);
    blk = NULL;
    return EXL_OK;
}

static void test_block(unsigned seeds)
{
    struct exl_start st = {.argv = "prog\0-a\0\0last",
                           .argv_len = 14,
                           .envp = "PATH=/bin\0HOME=/",
                           .envp_len = 17,
                           .nports = 6,
                           .nints = 5,
                           .ndtable = 3,
                           .phdr = 0x400040,
                           .phdrsz = 224,
                           .entry = 0x401040};
    CHECK(exl_arrays(6, 5, 3, &st.arrays) == EXL_OK);
    CHECK(check_block(&st) == EXL_OK);
    size_t bytes = 0;
    uint64_t sp = 0;
    CHECK(exl_block_size(&st, &bytes, &sp) == EXL_OK && bytes == EXL_PAGE);
    /* 8 * (3 + 4 + 2 + 12) + 31 bytes below the top, rounded down to 16. */
    CHECK(sp == ((EXL_STACK_HI - 199u) & ~15ull));
    /* Nothing at all: argc 0, two nulls, the data. */
    struct exl_start none = st;
    none.argv_len = none.envp_len = 0;
    none.argv = none.envp = NULL;
    CHECK(check_block(&none) == EXL_OK);
    CHECK(exl_block_size(&none, &bytes, &sp) == EXL_OK && sp == EXL_STACK_HI - 128u);
    /* A string without its end. */
    struct exl_start cut = st;
    cut.argv_len = 13;
    CHECK(check_block(&cut) == EXL_EINVAL);
    cut = st;
    cut.envp_len = 16;
    CHECK(check_block(&cut) == EXL_EINVAL);
    cut.envp_len = 10;
    CHECK(check_block(&cut) == EXL_OK);
    /* 128 KiB together: taken; a byte more, either way: E2BIG. */
    char *big = malloc(EXL_ARGS_MAX + 2u);
    memset(big, 'x', EXL_ARGS_MAX + 2u);
    for (size_t i = 99; i < EXL_ARGS_MAX + 2u; i += 100) {
        big[i] = '\0';
    }
    big[EXL_ARGS_MAX - 1u] = big[EXL_ARGS_MAX] = big[EXL_ARGS_MAX + 1u] = '\0';
    struct exl_start b = st;
    b.argv = big, b.argv_len = EXL_ARGS_MAX, b.envp = NULL, b.envp_len = 0;
    CHECK(check_block(&b) == EXL_OK);
    b.argv_len = EXL_ARGS_MAX + 1u;
    CHECK(check_block(&b) == EXL_E2BIG);
    b.argv = NULL, b.argv_len = 0, b.envp = big, b.envp_len = EXL_ARGS_MAX;
    CHECK(check_block(&b) == EXL_OK);
    b.envp_len = EXL_ARGS_MAX + 1u;
    CHECK(check_block(&b) == EXL_E2BIG);
    b.argv = big, b.argv_len = 1000, b.envp = big + 1000, b.envp_len = EXL_ARGS_MAX - 1000u;
    CHECK(check_block(&b) == EXL_OK);
    b.envp_len++;
    CHECK(check_block(&b) == EXL_E2BIG);
    b.argv_len = 1100, b.envp = big, b.envp_len = EXL_ARGS_MAX;
    CHECK(check_block(&b) == EXL_E2BIG);
    b.argv_len = EXL_ARGS_MAX, b.envp_len = 100;
    CHECK(check_block(&b) == EXL_E2BIG);
    b.argv_len = ~(size_t)0, b.envp_len = 2;
    CHECK(exl_block_size(&b, &bytes, &sp) == EXL_E2BIG);
    b.argv_len = 2, b.envp_len = ~(size_t)0;
    CHECK(exl_block_size(&b, &bytes, &sp) == EXL_E2BIG);
    /* The most pointers 128 KiB can ask for: every string empty. */
    memset(big, 0, EXL_ARGS_MAX);
    b.argv = big, b.argv_len = EXL_ARGS_MAX / 2u, b.envp = big, b.envp_len = EXL_ARGS_MAX / 2u;
    CHECK(check_block(&b) == EXL_OK);
    CHECK(exl_block_size(&b, &bytes, &sp) == EXL_OK && bytes < EXL_STACK_SIZE / 4u && sp > EXL_STACK_LO);

    for (unsigned k = 0; k < seeds * 20u; k++) {
        size_t an = rng() % 3u == 0 ? 0 : rng() % 6000u, en = rng() % 3u == 0 ? 0 : rng() % 6000u;
        for (size_t i = 0; i < an + en; i++) {
            big[i] = rng() % 7u == 0 ? '\0' : (char)('a' + rng() % 26u);
        }
        if (an != 0) {
            big[an - 1u] = '\0';
        }
        if (en != 0) {
            big[an + en - 1u] = '\0';
        }
        struct exl_start r = {.argv = big, .argv_len = an, .envp = big + an, .envp_len = en};
        r.nports = (uint32_t)(rng() % 8u), r.nints = (uint32_t)(rng() % 8u), r.ndtable = (uint32_t)(rng() % 300u);
        r.phdr = rng(), r.phdrsz = rng(), r.entry = rng();
        CHECK(exl_arrays(r.nports, r.nints, r.ndtable, &r.arrays) == EXL_OK);
        CHECK(check_block(&r) == EXL_OK);
    }
    free(big);
}

int main(int argc, char **argv)
{
    unsigned seeds = argc > 1 ? (unsigned)atoi(argv[1]) : 200u;
    test_head();
    test_head_phdr_place();
    test_segment();
    test_segment_random(seeds);
    test_arrays();
    test_block(seeds);
    printf("test-execlay: %lu checks, %lu failed\n", checks, failed);
    return failed != 0;
}
