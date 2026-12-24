/* SPDX-License-Identifier: GPL-3.0-only */
/* fuzz_elf.c - libFuzzer on the root task's ELF validator (Phase 2 step 6;
 * §8.1). Any input: no out-of-bounds read (ASan), no undefined behaviour
 * (UBSan), and every accepted image keeps elf.h's promises. */
#include "elf.h"
#include "elf_promises.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char why[128];
    struct elf_image im;
    if (elf_validate(data, size, 0x400000u, 0x800000000000ull, &im) == KERR_OK &&
        !elf_promises_hold(&im, size, 0x400000u, 0x800000000000ull, why, sizeof why)) {
        fprintf(stderr, "fuzz_elf: accepted an image where %s\n", why);
        abort();
    }
    /* The same file with only its first bytes read (elf_validate_part;
     * Phase 7 step 7): nothing past them is read (the copy ends there),
     * and what is accepted is what the whole file gives. */
    if (size != 0) {
        size_t have = (size_t)data[size - 1] * 16u < size ? (size_t)data[size - 1] * 16u : size;
        uint8_t *part = malloc(have + 1u);
        struct elf_image pm;
        if (part == NULL) {
            abort();
        }
        memcpy(part, data, have);
        if (elf_validate_part(part, have, size, 0x400000u, 0x800000000000ull, &pm) == KERR_OK &&
            (elf_validate(data, size, 0x400000u, 0x800000000000ull, &im) != KERR_OK || pm.entry != im.entry ||
             pm.nsegments != im.nsegments || memcmp(pm.seg, im.seg, im.nsegments * sizeof im.seg[0]) != 0)) {
            fprintf(stderr, "fuzz_elf: a part accepted that the whole file isn't\n");
            abort();
        }
        free(part);
    }
    return 0;
}
