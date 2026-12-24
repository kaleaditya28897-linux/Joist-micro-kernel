/* SPDX-License-Identifier: GPL-3.0-only */
/* execlay.c - see execlay.h. */
#include "execlay.h"

static uint64_t get(const uint8_t *p, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = n; i > 0; i--) {
        v = v << 8 | p[i - 1u];
    }
    return v;
}

static void put64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

int exl_head(const uint8_t *head, size_t have, uint64_t size, struct elf_image *img, uint64_t *phdr,
             uint64_t *phdrsz)
{
    if (have < size && have != EXL_HEAD) {
        return EXL_ENOEXEC; /* a longer file's head is EXL_HEAD bytes (more than the file has: the validator's refusal) */
    }
    /* A script is named for what it is (Phase 8's); the validator would
     * refuse it too, as it refuses PT_INTERP and PT_DYNAMIC. */
    if (have >= 2u && head[0] == '#' && head[1] == '!') {
        return EXL_ENOEXEC;
    }
    if (elf_validate_part(head, have, size, EXL_USER_LO, EXL_USER_HI, img) != KERR_OK) {
        return EXL_ENOEXEC;
    }
    /* Where the program finds its own program headers: the loaded segment
     * whose file bytes hold them (glibcroot's find_phdr). The validator
     * has checked that the headers lie in the bytes read. */
    uint64_t phoff = get(head + 32, 8);
    uint64_t phnum = get(head + 56, 2);
    for (uint32_t i = 0; i < img->nsegments; i++) {
        const struct elf_segment *s = &img->seg[i];
        if (s->offset <= phoff && phoff + phnum * 56u <= s->offset + s->filesz) {
            *phdr = s->vaddr + (phoff - s->offset);
            *phdrsz = phnum * 56u;
            return EXL_OK;
        }
    }
    return EXL_ENOEXEC;
}

void exl_segment(const struct elf_segment *s, struct exl_seg *out)
{
    uint64_t lead = s->vaddr % EXL_PAGE; /* the offset's too: the validator's rule */
    uint64_t va = s->vaddr / EXL_PAGE;
    uint64_t end = (s->vaddr + s->memsz + EXL_PAGE - 1u) / EXL_PAGE; /* the page past its last */
    uint64_t full = s->filesz == 0 ? 0 : (lead + s->filesz) / EXL_PAGE;
    uint64_t rest = s->filesz == 0 ? 0 : (lead + s->filesz) % EXL_PAGE;
    *out = (struct exl_seg){0};
    out->perms = (s->flags & ELF_SEG_W ? EXL_W : 0u) | (s->flags & ELF_SEG_X ? EXL_X : 0u);
    out->file_va = va;
    out->file_pages = full;
    out->file_first = s->offset / EXL_PAGE;
    va += full;
    if (rest != 0) {
        out->part_va = va;
        out->part_off = (s->offset / EXL_PAGE + full) * EXL_PAGE;
        out->part_len = (uint32_t)rest;
        va++;
    }
    out->anon_va = va;
    out->anon_pages = end > va ? end - va : 0;
}

static uint32_t pages_of(uint32_t n)
{
    return (uint32_t)(((uint64_t)n * 4u + EXL_PAGE - 1u) / EXL_PAGE);
}

int exl_arrays(uint32_t nports, uint32_t nints, uint32_t ndtable, struct exl_arrays *out)
{
    if (nports > EXL_PORTS_MAX || nints > EXL_INTS_MAX || ndtable > EXL_DTABLE_MAX) {
        return EXL_EINVAL;
    }
    *out = (struct exl_arrays){0};
    uint64_t at = EXL_ARRAYS_VA;
    out->ports_pages = pages_of(nports);
    out->ports = nports != 0 ? at : 0;
    at += (uint64_t)out->ports_pages * EXL_PAGE;
    out->ints_pages = pages_of(nints);
    out->ints = nints != 0 ? at : 0;
    at += (uint64_t)out->ints_pages * EXL_PAGE;
    out->dtable_pages = pages_of(ndtable);
    out->dtable = ndtable != 0 ? at : 0;
    return EXL_OK;
}

#define HSD_WORDS 12u

/* The strings in S[0, N): how many, or -1 if the last has no NUL. */
static int64_t count(const char *s, size_t n)
{
    int64_t c = 0;
    if (n != 0 && s[n - 1u] != '\0') {
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        c += s[i] == '\0';
    }
    return c;
}

int exl_block_size(const struct exl_start *st, size_t *bytes, uint64_t *sp)
{
    if (st->argv_len > EXL_ARGS_MAX || st->envp_len > EXL_ARGS_MAX - st->argv_len) {
        return EXL_E2BIG;
    }
    int64_t argc = count(st->argv, st->argv_len), envc = count(st->envp, st->envp_len);
    if (argc < 0 || envc < 0) {
        return EXL_EINVAL;
    }
    uint64_t need = 8u * (3u + (uint64_t)argc + (uint64_t)envc + HSD_WORDS) + st->argv_len + st->envp_len;
    uint64_t at = (EXL_STACK_HI - need) & ~15ull;
    *sp = at;
    *bytes = (size_t)(EXL_STACK_HI - at / EXL_PAGE * EXL_PAGE);
    return EXL_OK;
}

/* The pointers of the strings in S[0, N), which go at address VA, written
 * from W on, and a null after; the place past it. */
static uint8_t *pointers(uint8_t *w, const char *s, size_t n, uint64_t va)
{
    for (size_t i = 0; i < n; i++) {
        if (i == 0 || s[i - 1u] == '\0') {
            put64(w, va + i);
            w += 8;
        }
    }
    put64(w, 0);
    return w + 8;
}

void exl_block(const struct exl_start *st, uint8_t *out, size_t bytes, uint64_t sp)
{
    for (size_t i = 0; i < bytes; i++) {
        out[i] = 0;
    }
    uint64_t base = EXL_STACK_HI - bytes; /* out[0]'s address */
    uint64_t strings = EXL_STACK_HI - st->argv_len - st->envp_len;
    uint8_t *w = out + (sp - base);
    put64(w, (uint64_t)count(st->argv, st->argv_len));
    w = pointers(w + 8, st->argv, st->argv_len, strings);
    w = pointers(w, st->envp, st->envp_len, strings + st->argv_len);
    const uint64_t d[HSD_WORDS] = {0, /* flags */
                                   st->arrays.dtable,
                                   st->ndtable,
                                   st->arrays.ports,
                                   st->nports,
                                   st->arrays.ints,
                                   st->nints,
                                   EXL_STACK_LO,
                                   EXL_STACK_SIZE,
                                   st->phdr,
                                   st->phdrsz,
                                   st->entry};
    for (unsigned i = 0; i < HSD_WORDS; i++) {
        put64(w + 8u * i, d[i]);
    }
    uint8_t *s = out + (strings - base);
    for (size_t i = 0; i < st->argv_len; i++) {
        s[i] = (uint8_t)st->argv[i];
    }
    for (size_t i = 0; i < st->envp_len; i++) {
        s[st->argv_len + i] = (uint8_t)st->envp[i];
    }
}
