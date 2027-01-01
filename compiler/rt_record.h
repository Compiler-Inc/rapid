/*
 * rt_record.h: how the rt_*.c files write one record, and what the records of all nominal types share.
 */
#ifndef RT_RECORD_H
#define RT_RECORD_H

#include "rt_type.h"

typedef enum {
    LINK_LOCAL = 0,     /* seen in this object only */
    LINK_SHARED,        /* any object may contain it, the linker keeps one */
    LINK_HIDDEN,        /* seen in this module */
    LINK_PUBLIC,
} Link;

typedef struct { RtEmit *e; MeBuilder *me; int sec; const char *sym; size_t start; } Rec;

static inline bool defined(const RtEmit *e, const char *sym) {
    int i = me_find_sym(&e->mod->me, sym);
    return i >= 0 && e->mod->me.syms[i].sec_idx >= 0;
}

static inline Rec begin(RtEmit *e, int sec, uint32_t align_p2, const char *sym, Link link) {
    Rec r = { e, &e->mod->me, sec, sym, 0 };
    me_align(r.me, sec, align_p2);
    r.start = r.me->secs[sec].len;
    me_def_here(r.me, sym, sec, link != LINK_LOCAL, link == LINK_SHARED, link == LINK_SHARED || link == LINK_HIDDEN);
    return r;
}

static inline void put16(Rec *r, size_t v) {
    if (v > UINT16_MAX) rt_refuse(r->e, "%s: more than 65535 generic parameters or requirements", r->sym);
    me_emit_u16(r->me, r->sec, (uint16_t)v);
}
static inline void put32(Rec *r, uint32_t v) { me_emit_u32(r->me, r->sec, v); }

/* The distance from here to `target`. The low bits of a distance are free: `flags`. */
static inline void put_ref(Rec *r, const char *target, int32_t flags) {
    if (!target) { put32(r, 0); return; }
    me_emit_rel32(r->me, r->sec, target, r->sym, flags - (int32_t)(r->me->secs[r->sec].len - r->start));
}

static inline bool done(RtEmit *e) {
    const char *error = me_error(&e->mod->me);
    return e->error ? false : error ? rt_refuse(e, "%s", error) : true;
}

/* ---- rt_nominal.c ---- */

/* Who can see a type decides how its symbols are linked. */
Link rt_link_of(const RtEmit *e, const RtDecl *d);
/* The name of a declaration as a C string. */
const char *rt_name_text(RtEmit *e, const char *text);
/* What the descriptor of a type names as its context. */
const char *rt_parent_context(RtEmit *e, const RtDecl *d);
/* The field record of a type at `sym`. `kind`: what the record says it is. */
bool rt_emit_fields(RtEmit *e, const RtDecl *d, const char *sym, unsigned kind, Link link);
/* The entry of a type in the list that the runtime searches. */
bool rt_lists_type(RtEmit *e, const RtDecl *d, const char *descriptor);
/* Size and alignment for those who read a process from outside, of a type without records of its fields or cases. */
bool rt_emit_builtin_record(RtEmit *e, const RtDecl *d, const RtLayout *l, Link link);

/* ---- rt_generic.c ---- */

bool rt_emit_generic_accessor(RtEmit *e, const RtDecl *d);
bool rt_emit_singleton_accessor(RtEmit *e, const RtDecl *d);
bool rt_emit_value_instantiation(RtEmit *e, const char *sym, size_t bytes);
/* Memory that is zero when the program starts, for the runtime. */
void rt_reserve(RtEmit *e, const char *sym, size_t bytes, uint32_t align_p2);

#endif /* RT_RECORD_H */
