/* SPDX-License-Identifier: GPL-3.0-only */
/* test_elf.c - the root task's ELF validator (Phase 2 step 6): unit tests,
 * and a property test that corrupts valid images and checks every image the
 * validator accepts against its promises (elf.h). */
#include "elf.h"
#include "elf_promises.h"
#include "harness.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define ULO 0x400000u /* user range used throughout */
#define UHI 0x800000000000ull

static uint8_t img[8192];

static void w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void w64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

/* Program header i of the image under construction. */
static uint8_t *ph(int i)
{
    return img + 64 + 56 * i;
}

static void set_ph(int i, uint32_t type, uint32_t flags, uint64_t off, uint64_t vaddr,
                   uint64_t filesz, uint64_t memsz)
{
    w32(ph(i), type);
    w32(ph(i) + 4, flags);
    w64(ph(i) + 8, off);
    w64(ph(i) + 16, vaddr);
    w64(ph(i) + 24, vaddr); /* p_paddr: unused */
    w64(ph(i) + 32, filesz);
    w64(ph(i) + 40, memsz);
    w64(ph(i) + 48, 4096);
}

/* A valid two-segment executable: text (R+X) at 0x401000 from file offset
 * 0x1000, data (R+W) at 0x402000 from 0x1800, with .bss. */
static size_t build(void)
{
    memset(img, 0, sizeof img);
    img[0] = 0x7f;
    img[1] = 'E';
    img[2] = 'L';
    img[3] = 'F';
    img[4] = 2;        /* ELFCLASS64 */
    img[5] = 1;        /* little-endian */
    img[6] = 1;        /* EV_CURRENT */
    w16(img + 16, 2);  /* ET_EXEC */
    w16(img + 18, 62); /* EM_X86_64 */
    w32(img + 20, 1);
    w64(img + 24, 0x401010); /* entry */
    w64(img + 32, 64);       /* phoff */
    w16(img + 52, 64);
    w16(img + 54, 56);
    w16(img + 56, 3);
    set_ph(0, 1, 5, 0x1000, 0x401000, 0x200, 0x200);
    set_ph(1, 1, 6, 0x1800, 0x402800, 0x100, 0x2000);
    set_ph(2, 0x6474e551u, 6, 0, 0, 0, 0); /* PT_GNU_STACK: ignored */
    return 0x1900;
}

static kerr check(size_t size)
{
    struct elf_image im;
    return elf_validate(img, size, ULO, UHI, &im);
}

JT_TEST(elf_accepts_a_valid_executable)
{
    size_t n = build();
    struct elf_image im;
    JT_REQUIRE(elf_validate(img, n, ULO, UHI, &im) == KERR_OK);
    JT_CHECK(im.entry == 0x401010 && im.nsegments == 2);
    JT_CHECK(im.seg[0].vaddr == 0x401000 && im.seg[0].flags == (ELF_SEG_R | ELF_SEG_X));
    JT_CHECK(im.seg[1].memsz == 0x2000 && im.seg[1].filesz == 0x100 &&
             im.seg[1].flags == (ELF_SEG_R | ELF_SEG_W));
}

JT_TEST(elf_header_checks)
{
    size_t n = build();
    JT_CHECK(check(63) == KERR_INVAL); /* shorter than a header */
    img[0] = 0x7e;
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    img[4] = 1; /* 32-bit */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    img[5] = 2; /* big-endian */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w16(img + 16, 3); /* ET_DYN */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w16(img + 18, 183); /* aarch64 */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w16(img + 54, 64); /* wrong phentsize */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w16(img + 56, 0);
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w16(img + 56, 17); /* more than ELF_MAX_PHDRS */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(img + 32, UINT64_MAX - 10); /* phoff wraps */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    JT_CHECK(check(64 + 56 * 3 - 1) == KERR_INVAL); /* headers cut short */
    struct elf_image im;
    JT_CHECK(elf_validate(img, n, UHI, ULO, &im) == KERR_INVAL); /* empty user range */
    JT_CHECK(elf_validate(NULL, n, ULO, UHI, &im) == KERR_INVAL);
}

/* Program headers running past the end of the file, with nothing else
 * wrong: the segments carry no file bytes, so only the header bound can
 * refuse it. The image is copied into an exact-sized heap buffer, so an
 * over-read is also an ASan error, not a read of the test's spare space. */
JT_TEST(elf_phdrs_past_end_refused)
{
    build();
    set_ph(0, 1, 5, 0, 0x401000, 0, 0x200); /* text: no file bytes */
    set_ph(1, 1, 6, 0, 0x403000, 0, 0x100); /* data: no file bytes */
    size_t n = 64 + 56 * 2 + 10;            /* the third header is cut off */
    uint8_t *exact = malloc(n);
    JT_REQUIRE(exact != NULL);
    memcpy(exact, img, n);
    struct elf_image im;
    JT_CHECK(elf_validate(exact, n, ULO, UHI, &im) == KERR_INVAL);
    free(exact);
    /* The same image with all three headers present is valid. */
    JT_CHECK(check(64 + 56 * 3) == KERR_OK);
}

/* A file of which only the first bytes were read (Phase 7 step 7:
 * execstub): the headers must be in the bytes read, the segments' bytes in
 * the file. */
JT_TEST(elf_part_takes_the_size_apart_from_the_bytes_read)
{
    size_t n = build(); /* 0x1900 bytes: text at 0x1000, data at 0x1800 */
    struct elf_image im, whole;
    JT_REQUIRE(elf_validate(img, n, ULO, UHI, &whole) == KERR_OK);
    /* The headers alone, exactly: the same answer as the whole file's. */
    size_t heads = 64 + 56 * 3;
    for (size_t have = heads; have <= n; have += 97) {
        memset(&im, 0xa5, sizeof im);
        JT_REQUIRE(elf_validate_part(img, have, n, ULO, UHI, &im) == KERR_OK);
        JT_CHECK(im.entry == whole.entry && im.nsegments == whole.nsegments &&
                 memcmp(im.seg, whole.seg, whole.nsegments * sizeof im.seg[0]) == 0);
    }
    /* Never a byte past the bytes read: a copy that ends there (ASan). */
    uint8_t *exact = malloc(heads);
    JT_REQUIRE(exact != NULL);
    memcpy(exact, img, heads);
    JT_CHECK(elf_validate_part(exact, heads, n, ULO, UHI, &im) == KERR_OK);
    /* A program header past them: refused, though the file has it. */
    JT_CHECK(elf_validate_part(exact, heads - 1, n, ULO, UHI, &im) == KERR_INVAL);
    JT_CHECK(elf_validate_part(exact, 64 + 56 * 2, n, ULO, UHI, &im) == KERR_INVAL);
    /* Less than an ELF header read, however large the file. */
    JT_CHECK(elf_validate_part(exact, 63, n, ULO, UHI, &im) == KERR_INVAL);
    JT_CHECK(elf_validate_part(exact, 0, n, ULO, UHI, &im) == KERR_INVAL);
    /* (Fewer than a header's bytes there at all: nothing past them is read;
     * the sanitizer builds see it.) */
    uint8_t *few = malloc(63);
    JT_REQUIRE(few != NULL);
    memcpy(few, img, 63);
    JT_CHECK(elf_validate_part(few, 63, n, ULO, UHI, &im) == KERR_INVAL);
    free(few);
    /* More read than the file has: refused. */
    JT_CHECK(elf_validate_part(exact, heads, heads - 1, ULO, UHI, &im) == KERR_INVAL);
    JT_CHECK(elf_validate_part(exact, heads, 0, ULO, UHI, &im) == KERR_INVAL);
    {
        /* ... whatever the segments say: one whose segments take no bytes
         * from the file is valid at its headers' size, and at no less. */
        static uint8_t bss[64 + 56 * 3];
        memcpy(bss, exact, heads);
        memcpy(img, exact, heads);
        set_ph(0, 1, 5, 0, 0x401000, 0, 0x200);
        set_ph(1, 1, 6, 0, 0x403000, 0, 0x100);
        memcpy(bss, img, heads);
        JT_CHECK(elf_validate_part(bss, heads, heads, ULO, UHI, &im) == KERR_OK);
        JT_CHECK(elf_validate_part(bss, heads, heads - 1, ULO, UHI, &im) == KERR_INVAL);
        JT_CHECK(elf_validate_part(bss, heads, 64, ULO, UHI, &im) == KERR_INVAL);
        (void)build();
    }
    /* A segment's bytes past the file's end: refused by the size, not by
     * the bytes read (data: 0x100 bytes at 0x1800). */
    JT_CHECK(elf_validate_part(exact, heads, 0x1900, ULO, UHI, &im) == KERR_OK);
    JT_CHECK(elf_validate_part(exact, heads, 0x18ff, ULO, UHI, &im) == KERR_INVAL);
    JT_CHECK(elf_validate_part(exact, heads, 0x1800, ULO, UHI, &im) == KERR_INVAL);
    JT_CHECK(elf_validate_part(exact, heads, heads, ULO, UHI, &im) == KERR_INVAL);
    /* A file larger than a size_t of the bytes read could say. */
    JT_CHECK(elf_validate_part(exact, heads, UINT64_MAX, ULO, UHI, &im) == KERR_OK);
    /* A TLS template's bytes too: in the file, not in the bytes read. */
    memcpy(img, exact, heads);
    w16(img + 56, 4);
    set_ph(3, 7, 4, 0x1800, 0x402800, 0x80, 0x100); /* PT_TLS in the data */
    JT_CHECK(elf_validate_part(img, 64 + 56 * 4, 0x1900, ULO, UHI, &im) == KERR_OK);
    JT_CHECK(elf_validate_part(img, 64 + 56 * 4, 0x187f, ULO, UHI, &im) == KERR_INVAL);
    free(exact);
}

JT_TEST(elf_segment_checks)
{
    size_t n = build();
    w64(ph(0) + 32, 0x300); /* filesz > memsz */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(1) + 8, 0x1890); /* file bytes past the end */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(0) + 8, UINT64_MAX - 0xfff); /* offset wraps */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(0) + 16, 0x401100); /* vaddr and offset not congruent mod 4 KiB */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(0) + 16, 0x1000); /* below the user range */
    w64(img + 24, 0x1010);
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(1) + 40, UHI); /* runs past the user range */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(1) + 16, UINT64_MAX - 0x7ff); /* vaddr + memsz wraps */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(1) + 16, 0x401800); /* shares text's page */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    set_ph(0, 1, 6, 0x1800, 0x402800, 0x100, 0x2000); /* unsorted: data first */
    set_ph(1, 1, 5, 0x1000, 0x401000, 0x200, 0x200);
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w32(ph(1) + 4, 7); /* R+W+X */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(ph(0) + 40, 0); /* empty segment */
    w64(ph(0) + 32, 0);
    JT_CHECK(check(n) == KERR_INVAL);
}

JT_TEST(elf_entry_and_types)
{
    size_t n = build();
    w64(img + 24, 0x402900); /* in the data segment, not executable */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w64(img + 24, 0x401200); /* just past text */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w32(ph(2), 3); /* PT_INTERP */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w32(ph(2), 2); /* PT_DYNAMIC */
    JT_CHECK(check(n) == KERR_INVAL);
    /* A TLS template: accepted in the data segment, at its place there
     * (data is at 0x402800 from file offset 0x1800); refused anywhere else. */
    n = build();
    set_ph(2, 7, 4, 0x1810, 0x402810, 0x20, 0x40);
    JT_CHECK(check(n) == KERR_OK);
    set_ph(2, 7, 4, 0x1810, 0x404810, 0x20, 0x40); /* past every segment */
    JT_CHECK(check(n) == KERR_INVAL);
    set_ph(2, 7, 4, 0x1810, 0x404000, 0x20, 0x1000); /* runs off the data segment's end */
    JT_CHECK(check(n) == KERR_INVAL);
    set_ph(2, 7, 4, 0x1820, 0x402810, 0x20, 0x40); /* its bytes elsewhere in the file */
    JT_CHECK(check(n) == KERR_INVAL);
    set_ph(2, 7, 4, 0x1810, 0x402810, 0x40, 0x20); /* file size > memory size */
    JT_CHECK(check(n) == KERR_INVAL);
    set_ph(2, 7, 4, 0x1810, 0x402810, 0x20, 0x40);
    w16(img + 56, 4);
    set_ph(3, 7, 4, 0x1810, 0x402810, 0x20, 0x40); /* a second one */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w32(ph(0), 4); /* text becomes a note: no executable segment left */
    JT_CHECK(check(n) == KERR_INVAL);
    n = build();
    w32(ph(2), 4); /* a note is ignored */
    JT_CHECK(check(n) == KERR_OK);
}

/* ---- property test ---- */

static uint64_t rng_state;

static uint64_t rng(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1DULL;
}

JT_TEST(props_elf_corruption)
{
    char why[128];
    unsigned long accepted = 0;
    unsigned long refused = 0;
    unsigned long part_ok = 0, part_short = 0;
    rng_state = 0x5eed;
    for (int iter = 0; iter < 200000; iter++) {
        size_t n = build();
        /* Corrupt: flip bits, overwrite header fields, or truncate. */
        int edits = 1 + (int)(rng() % 4);
        for (int e = 0; e < edits; e++) {
            uint64_t r = rng();
            switch (r % 4) {
            case 0: /* a bit anywhere in the headers */
                img[(r >> 8) % (64 + 56 * 3)] ^= (uint8_t)(1u << ((r >> 32) % 8));
                break;
            case 1: /* a program-header word set to something nasty */
                w64(ph((int)((r >> 8) % 3)) + 8 * (1 + (r >> 16) % 5),
                    (r >> 40) % 2 ? (rng() & 0xffffffu) : rng());
                break;
            case 2: /* phoff / phnum / entry */
                if ((r >> 8) % 3 == 0) {
                    w64(img + 32, rng() % 300);
                } else if ((r >> 8) % 3 == 1) {
                    w16(img + 56, (uint16_t)(rng() % 20));
                } else {
                    w64(img + 24, 0x400000u + rng() % 0x4000);
                }
                break;
            default: /* truncate */
                n = (size_t)(rng() % (n + 1));
                break;
            }
        }
        struct elf_image im;
        /* The headers read alone, the size beside them: the same answer
         * as the whole file's, unless a program header lies past what was
         * read (then refused, never read). */
        {
            struct elf_image part;
            size_t have = (size_t)(rng() % (n + 1));
            uint8_t *bytes = malloc(have + 1);
            JT_REQUIRE(bytes != NULL);
            memcpy(bytes, img, have);
            kerr wr = elf_validate(img, n, ULO, UHI, &im);
            kerr pr = elf_validate_part(bytes, have, n, ULO, UHI, &part);
            uint64_t heads = (uint64_t)img[32] + ((uint64_t)img[33] << 8) + 56u * (img[56] + ((unsigned)img[57] << 8));
            int head_in = have >= 64 && img[34] == 0 && img[35] == 0 && img[36] == 0 && img[37] == 0 && img[38] == 0 &&
                          img[39] == 0 && heads <= have;
            if (pr == KERR_OK &&
                (wr != KERR_OK || part.entry != im.entry || part.nsegments != im.nsegments ||
                 memcmp(part.seg, im.seg, im.nsegments * sizeof im.seg[0]) != 0)) {
                fprintf(stderr, "  iteration %d: a part accepted that the whole file isn't\n", iter);
                JT_CHECK(0);
            }
            if (pr != KERR_OK && wr == KERR_OK && head_in) {
                fprintf(stderr, "  iteration %d: headers all read, the file valid, the part refused\n", iter);
                JT_CHECK(0);
            }
            part_ok += pr == KERR_OK;
            part_short += pr != KERR_OK && wr == KERR_OK;
            free(bytes);
        }
        if (elf_validate(img, n, ULO, UHI, &im) == KERR_OK) {
            accepted++;
            if (!elf_promises_hold(&im, n, ULO, UHI, why, sizeof why)) {
                fprintf(stderr, "  iteration %d accepted an image that %s\n", iter, why);
                JT_CHECK(0);
                return;
            }
        } else {
            refused++;
        }
    }
    fprintf(stderr, "  coverage accepted=%lu refused=%lu; of parts: accepted=%lu, refused for a header not read=%lu\n",
            accepted, refused, part_ok, part_short);
    JT_CHECK(accepted > 1000 && refused > 1000); /* both sides exercised */
    JT_CHECK(part_ok > 1000 && part_short > 1000);
}
