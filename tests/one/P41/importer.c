#include "importer.h"

#include <stdio.h>
#include <stdlib.h>

static const ChHeaders *headers;
static Arena *arena;
static ONE_VEC(Dcl *) funcs;
static uint32_t *slots, slot_count;          /* 1 + index in funcs */

void imp_use(OneCx *cx, const ChHeaders *h) {
    headers = h;
    arena = cx->module->arena;
    funcs.items = NULL;
    funcs.count = funcs.cap = 0;
    slot_count = 1u << 17;
    slots = ONE_NEW_N(arena, uint32_t, slot_count);
}

const Dcl *imp_func(StrView name) {
    uint32_t i = sv_hash(name) & (slot_count - 1);
    for (; slots[i]; i = (i + 1) & (slot_count - 1))
        if (sv_eq(funcs.items[slots[i] - 1]->name, name)) return funcs.items[slots[i] - 1];
    Dcl *d = ONE_NEW(arena, Dcl);
    d->kind = DCL_FUNC;
    d->name = name;
    d->file = UINT32_MAX;
    d->id = funcs.count;
    *ONE_PUSH(arena, &funcs) = d;
    slots[i] = funcs.count;
    return d;
}

static StrView changed_name, changed_text;

void imp_text(StrView name, StrView text) {
    changed_name = name;
    changed_text = text;
}

bool dcl_c_text(OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out) {
    (void)cx;
    if (!name.len) name = near->name;
    if (changed_name.len && space == CB_ORDINARY && sv_eq(name, changed_name)) {
        *out = (CbText){.text = changed_text};
        return true;
    }
    const ChDecl *d = ch_find(headers, name, space == CB_TAG);
    if (d) *out = (CbText){.text = d->text, .pack = d->pack, .fp = d->apart ? CB_FP_APART : CB_FP_FUSED};
    return d != NULL;
}

uint32_t dcl_c_overloads(OneCx *cx, const Dcl *near, StrView name, const StrView **names) {
    StrView *list = ONE_NEW_N(cx->arena, StrView, 256);
    (void)near;
    const uint32_t count = ch_overloads(headers, name, list, 256);
    *names = list;
    return count < 256 ? count : 256;
}

const Dcl *dcl_c_decl(OneCx *cx, const Dcl *near, StrView name) {
    (void)cx;
    (void)near;
    return ch_find(headers, name, false) ? imp_func(name) : NULL;
}

char *imp_read_file(const char *path, size_t *length) {
    FILE *f = fopen(path, "rb");
    char *text = NULL;
    long size = 0;
    if (f && fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0) text = malloc((size_t)size + 1);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    fclose(f);
    text[size] = 0;
    *length = (size_t)size;
    return text;
}
