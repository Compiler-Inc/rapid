/*
 * world.h: a small object as our emission would make it: two functions, a struct without fields and a variable.
 */
#ifndef RAPIDC_ONE_P36_WORLD_H
#define RAPIDC_ONE_P36_WORLD_H

#include "em.h"

#include <unistd.h>

typedef struct World {
    OneCx *cx;
    MeBuilder me;
    EmModule em;
    int text, records, types, data;
    size_t f, g, descriptor;
} World;

static inline void range(World *w, EmRangeKind kind, int section, size_t start, const char *symbol) {
    EmRange r = {.kind = kind, .section = section, .start = (uint32_t)start,
                 .end = (uint32_t)w->me.secs[section].len, .symbol = symbol};
    *ONE_PUSH(w->cx->arena, &w->em.ranges) = r;
}

static inline void relative(World *w, int section, const char *target) {
    size_t at = w->me.secs[section].len;
    char base[32];
    snprintf(base, sizeof(base), "l_at_%d_%zu", section, at);
    int from = me_def(&w->me, base, section, at, false, false, false), to = me_sym(&w->me, target);
    w->me.syms[from].is_alt_entry = true;
    me_emit_u32(&w->me, section, 0);
    me_add_reloc(&w->me, section, (uint32_t)at, from, 0, 2, 1, ARM64_RELOC_SUBTRACTOR);
    me_add_reloc(&w->me, section, (uint32_t)at, to, 0, 2, 1, ARM64_RELOC_UNSIGNED);
}

#define NOP 0xD503201Fu
#define RETURN 0xD65F03C0u

static inline void make(World *w) {
    memset(w, 0, sizeof(*w));
    w->cx = one_test_cx("M");
    MeBuilder *m = &w->me;
    me_init(m);
    w->text = me_sec(m, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS);
    w->records = me_sec(m, "__TEXT", "__constg_swiftt", 2, 0);
    w->types = me_sec(m, "__TEXT", "__swift5_types", 2, S_ATTR_NO_DEAD_STRIP);
    w->data = me_sec(m, "__DATA", "__data", 3, 0);
    w->em = (EmModule){.cx = w->cx, .me = m};

    /* f: cbz x0, end; bl h; bl swift_retain; end: adrp + add A; ret */
    w->f = me_def_here(m, "_$s1M1fyyF", w->text, true, false, false) >= 0 ? m->secs[w->text].len : 0;
    me_emit_u32(m, w->text, 0xB4000060u);
    me_emit_bl(m, w->text, "_$s1M1hyyF");
    me_emit_bl(m, w->text, "_swift_retain");
    me_emit_adrp(m, w->text, 0, "_$s1M1AVMn");
    me_emit_add_pageoff(m, w->text, 0, 0, "_$s1M1AVMn");
    me_emit_u32(m, w->text, RETURN);
    range(w, EM_RANGE_CODE, w->text, w->f, "_$s1M1fyyF");
    size_t pad = me_emit_u32(m, w->text, NOP);
    range(w, EM_RANGE_PAD, w->text, pad, NULL);
    w->g = m->secs[w->text].len;
    me_def_here(m, "_$s1M1gyyF", w->text, true, false, true);
    me_emit_b(m, w->text, "_$s3Lib3runyyF");
    range(w, EM_RANGE_CODE, w->text, w->g, "$s1M1gyyF");

    /* A: a struct without fields */
    w->descriptor = m->secs[w->records].len;
    me_def_here(m, "_$s1M1AVMn", w->records, true, false, false);
    me_emit_u32(m, w->records, 0x51);
    for (int i = 0; i < 4; i++) relative(w, w->records, "_$s1M1AVMn");
    me_emit_u32(m, w->records, 0);
    me_emit_u32(m, w->records, 2);
    relative(w, w->types, "_$s1M1AVMn");
    me_def_here(m, "_$s1M1vSivp", w->data, true, false, true);
    me_emit_ptr(m, w->data, "_$s1M1AVMn");
}

static inline void drop(World *w) {
    me_free(&w->me);
    one_test_cx_free(w->cx);
}

static inline uint8_t *bytes_of(World *w, size_t *size) {
    char path[] = "/tmp/gate-test-XXXXXX";
    int file = mkstemp(path);
    if (file < 0) return NULL;
    close(file);
    uint8_t *bytes = NULL;
    const OneOptions *o = w->cx->options;
    FILE *f = me_write_obj_plat(&w->me, path, o->platform, o->min_os, o->sdk_version) ? fopen(path, "rb") : NULL;
    if (f && !fseek(f, 0, SEEK_END)) {
        *size = (size_t)ftell(f);
        rewind(f);
        bytes = one_alloc(w->cx->arena, *size);
        *size = fread(bytes, 1, *size, f);
    }
    if (f) fclose(f);
    unlink(path);
    return bytes;
}

#endif /* RAPIDC_ONE_P36_WORLD_H */
