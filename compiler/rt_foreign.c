/*
 * rt_foreign.c — records and metadata of types from C (rt_type.h): structs, unions, enums, typedefs and CF classes.
 *
 * No library owns such a type, so every object that uses it contains all of this, and the linker keeps one copy in an
 * image. Two images still have two. The accessor therefore hands its metadata to the runtime as a candidate only: the
 * runtime compares the names in the descriptors and gives back the first one that it was shown. The answer is cached.
 */
#include "rt_record.h"
#include "rt_source.h"

#include <stdio.h>
#include <string.h>

bool rt_need_foreign(RtEmit *e, const RtDecl *d) {
    if (!e->foreign) return rt_refuse(e, "the records of '%s', which is a C type, have no place here", d->name);
    return e->foreign(e->foreign_cx, d) || rt_refuse(e, "the records of '%s' cannot be written", d->name);
}

/* ---- Names ---- */

/* The name in Swift and, behind it, what tells the runtime which C type is meant if the name alone does not: `N` with the
 * C name if that is another one, `S` with the namespace of a type without a tag, `R` with the kind of a type that is made
 * up from the C one. Each part ends with a NUL, and so does the list. `parts`: there is such a list. */
static const char *import_name(RtEmit *e, const RtDecl *d, bool *parts) {
    const char *name = d->swift_name ? d->swift_name : d->name, *letters = d->letters ? d->letters : "";
    const char *abi = strcmp(name, d->name) != 0 ? d->name : NULL;
    bool alias = strcmp(letters, "a") == 0, related = letters[0] == 'L' && letters[1] && letters[1] != 'L';
    if (*letters && !alias && !related && (letters[1] || !strchr("VOC", *letters)))
        return rt_refuse(e, "how the runtime names '%s' is not known", d->name), NULL;
    *parts = abi || alias || related;
    if (!*parts) return rt_name_text(e, name);

    size_t room = strlen(name) + strlen(d->name) + 16u, n = strlen(name) + 1u;
    char *text = (char *)arena_alloc(e->arena, room, 1), kind[3] = { 'R', letters[0] ? letters[1] : '\0', '\0' };
    memcpy(text, name, n);
    if (abi) n += (size_t)snprintf(text + n, room - n, "N%s", abi) + 1u;
    if (alias) n += (size_t)snprintf(text + n, room - n, "St") + 1u;
    if (related) n += (size_t)snprintf(text + n, room - n, "%s", kind) + 1u;
    text[n++] = '\0';

    size_t size = n + 40u;
    char *sym = (char *)arena_alloc(e->arena, size, 1);
    int at = snprintf(sym, size, "l_.str.%zu.", n - 1u);
    for (size_t i = 0; i + 1u < n; i++) sym[at++] = text[i] ? text[i] : '_';
    sym[at] = '\0';
    if (!defined(e, sym)) {
        me_def_here(&e->mod->me, sym, e->mod->secs.text_const, false, false, false);
        me_emit(&e->mod->me, e->mod->secs.text_const, text, n);
    }
    return sym;
}

/* A type inside another one from C has that as its context; for all others it is the module of C. */
static const char *context_of(RtEmit *e, const RtDecl *d) {
    if (d->parent->kind == RT_DECL_MODULE || d->parent->origin != RT_ORIGIN_C) return rt_emit_context(e, d->parent);
    return rt_need_foreign(e, d->parent) ? rt_symbol(e, d->parent, RT_SYM_DESCRIPTOR) : NULL;
}

/* ---- Descriptors ---- */

typedef struct { const char *up, *name, *accessor, *fields, *super, *completion; bool parts; } Refs;

enum { IS_FOREIGN = 2 << 16, HAS_IMPORT_NAME = 4 << 16 };

static uint32_t kind_flags(const RtDecl *d) {
    return d->kind == RT_DECL_CLASS ? 16u : d->kind == RT_DECL_STRUCT ? 17u : 18u;
}

static bool descriptor(RtEmit *e, const RtDecl *d, const char *sym, const Refs *refs) {
    if (d->kind == RT_DECL_ENUM && d->nvalues > UINT32_MAX) return rt_refuse(e, "the values of '%s' are not known", d->name);
    Rec r = begin(e, e->mod->secs.constg_swiftt, 2, sym, LINK_SHARED);
    put32(&r, kind_flags(d) | IS_FOREIGN | (refs->parts ? HAS_IMPORT_NAME : 0u));
    put_ref(&r, refs->up, 0);
    put_ref(&r, refs->name, 0);
    put_ref(&r, refs->accessor, 0);
    put_ref(&r, refs->fields, 0);
    if (d->kind == RT_DECL_CLASS) {
        put_ref(&r, refs->super, 0);
        for (int i = 0; i < 5; i++) put32(&r, 0);       /* sizes and members, which nobody asks a CF class for */
    } else if (d->kind == RT_DECL_STRUCT) {
        put32(&r, (uint32_t)d->nfields);
        put32(&r, 2);                                   /* where the field offsets are, in words */
    } else {
        put32(&r, 0);
        put32(&r, (uint32_t)d->nvalues);
    }
    put_ref(&r, refs->completion, 0);
    return rt_lists_type(e, d, sym) && done(e);
}

bool rt_emit_builtin_record(RtEmit *e, const RtDecl *d, const RtLayout *l, Link link) {
    const char *sym = rt_type_symbol(e, rt_type_of_decl(e, d), "MB"), *self = rt_descriptor_typeref(e, d);
    if (!sym || !self) return false;
    Rec r = begin(e, e->mod->secs.builtin, 2, sym, link);
    put_ref(&r, self, 0);
    put32(&r, l->size);
    put32(&r, l->align | (l->bitwise_takable ? 0x10000u : 0u));
    put32(&r, l->stride);
    put32(&r, l->xi);
    return done(e);
}

/* ---- Metadata ---- */

/* `offsets`: of the fields of a struct. What a completion function writes to cannot be constant. */
static bool metadata(RtEmit *e, const RtDecl *d, const char *full, const char *table, const char *descriptor_symbol,
                     const uint32_t *offsets, bool writable) {
    MeBuilder *me = &e->mod->me;
    int sec = writable ? e->mod->secs.data : e->mod->secs.data_const;
    Rec r = begin(e, sec, 3, full, LINK_SHARED);
    me_emit_u64(me, sec, 0);
    me_emit_ptr(me, sec, table);
    me_emit_u64(me, sec, d->kind == RT_DECL_CLASS ? 0x203u : d->kind == RT_DECL_STRUCT ? 0x200u : 0x201u);
    me_emit_ptr(me, sec, descriptor_symbol);
    if (d->kind == RT_DECL_CLASS) {
        me_emit_u64(me, sec, 0);                        /* superclass, later */
        me_emit_u64(me, sec, 0);
    }
    for (size_t i = 0; d->kind == RT_DECL_STRUCT && i < d->nfields; i++) put32(&r, offsets[i]);
    me_align(me, sec, 3);
    return done(e);
}

enum { RET = 0xD65F03C0u };

/* x0: how complete the metadata has to be. Leaves it in x0 and its state in x1, 0 for complete. */
static bool accessor(RtEmit *e, const char *sym, const char *cache, const char *full) {
    MeBuilder *me = &e->mod->me;
    int data = e->mod->secs.data, text = e->mod->secs.text;
    begin(e, data, 3, cache, LINK_SHARED);
    me_emit_u64(me, data, 0);
    const Rec code = begin(e, text, 2, sym, LINK_SHARED);
    me_emit_adrp(me, text, 8, cache);
    me_emit_ldr_pageoff64(me, text, 8, 8, cache);
    size_t known = me_emit_cbnz_x_ph(me, text, 8);
    me_emit_u32(me, text, 0xA9BF7BFDu);                 /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, me_add_imm(29, 31, 0));
    me_emit_adr_sym(me, text, 1, full);
    me_emit_u32(me, text, me_add_imm(1, 1, 16));
    me_emit_bl(me, text, "_swift_getForeignTypeMetadata");
    size_t unfinished = me_emit_cbnz_x_ph(me, text, 1);
    me_emit_adr_sym(me, text, 8, cache);
    me_emit_u32(me, text, 0xC89FFD00u);                 /* stlr x0, [x8] */
    me_patch_cb(me, text, unfinished, me->secs[text].len);
    me_emit_u32(me, text, 0xA8C17BFDu);                 /* ldp x29, x30, [sp], #16 */
    me_emit_u32(me, text, RET);
    me_patch_cb(me, text, known, me->secs[text].len);
    me_emit_u32(me, text, me_mov_x(0, 8));
    me_emit_u32(me, text, me_movz_x(1, 0));
    me_emit_u32(me, text, RET);
    rt_wrote(e, sym, code.start);
    return done(e);
}

/* The runtime calls it once, with the metadata in x0 that it has chosen: the superclass goes into it. */
static bool completion(RtEmit *e, const char *sym, const char *super) {
    enum { ABSTRACT = 0xFF };                           /* the address is enough, or two classes could wait for each other */
    MeBuilder *me = &e->mod->me;
    int text = e->mod->secs.text;
    const Rec code = begin(e, text, 2, sym, LINK_LOCAL);
    me_emit_u32(me, text, 0xA9BE7BFDu);                 /* stp x29, x30, [sp, #-32]! */
    me_emit_u32(me, text, 0xF9000BF3u);                 /* str x19, [sp, #16] */
    me_emit_u32(me, text, me_add_imm(29, 31, 0));
    me_emit_u32(me, text, me_mov_x(19, 0));
    me_emit_u32(me, text, me_movz_x(0, ABSTRACT));
    me_emit_bl(me, text, super);
    me_emit_u32(me, text, 0xF9000A60u);                 /* str x0, [x19, #16] */
    me_emit_u32(me, text, me_movz_x(0, 0));             /* waits for nothing */
    me_emit_u32(me, text, me_movz_x(1, 0));
    me_emit_u32(me, text, 0xF9400BF3u);                 /* ldr x19, [sp, #16] */
    me_emit_u32(me, text, 0xA8C27BFDu);                 /* ldp x29, x30, [sp], #32 */
    me_emit_u32(me, text, RET);
    rt_wrote(e, sym, code.start);
    return done(e);
}

/* ---- Everything of a type ---- */

static bool can_be_written(RtEmit *e, const RtDecl *d) {
    if (d->origin != RT_ORIGIN_C || (d->kind != RT_DECL_CLASS && d->kind != RT_DECL_STRUCT && d->kind != RT_DECL_ENUM))
        return rt_refuse(e, "'%s' is no type from C", d->name);
    if (d->sig.ndepths || d->not_copyable || d->not_escapable || d->has_deinit)
        return rt_refuse(e, "'%s' from C is generic or cannot be copied", d->name);
    if (strstr(d->name, "___Anonymous_field"))
        return rt_refuse(e, "'%s' is only a part of the type around it", d->name);
    if (d->superclass && (d->superclass->kind != RT_TY_NOMINAL || d->superclass->decl->origin != RT_ORIGIN_C))
        return rt_refuse(e, "the superclass of '%s' is no CF class", d->name);
    return true;
}

bool rt_emit_foreign(RtEmit *e, const RtDecl *d) {
    const char *sym = rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    if (!sym || !can_be_written(e, d)) return false;
    if (defined(e, sym)) return true;
    bool value = d->kind != RT_DECL_CLASS, record = d->kind == RT_DECL_STRUCT;
    const RtLayout *l = value ? rt_decl_layout(e, d) : NULL;
    if (value && (!l || !l->fixed)) return rt_refuse(e, "the size of '%s' is not known", d->name);
    const uint32_t *offsets = record ? rt_field_offsets(e, d) : NULL;
    const char *cache = rt_type_symbol(e, rt_type_of_decl(e, d), "ML"), *full = rt_symbol(e, d, RT_SYM_FULL_METADATA);
    const char *table = rt_value_witness_symbol(e, d);
    Refs refs = { .up = context_of(e, d), .accessor = rt_symbol(e, d, RT_SYM_ACCESSOR) };
    refs.name = import_name(e, d, &refs.parts);
    if (!refs.up || !refs.name || !refs.accessor || !cache || !full || !table || (record && !offsets)) return false;
    if (record && (!(refs.fields = rt_symbol(e, d, RT_SYM_FIELDS)) || !rt_emit_fields(e, d, refs.fields, 0, LINK_SHARED)))
        return false;
    if (d->superclass) {
        const char *super = rt_symbol(e, d->superclass->decl, RT_SYM_ACCESSOR);
        refs.super = rt_typeref(e, d->superclass, NULL);
        refs.completion = rt_symbol(e, d, RT_SYM_COMPLETION);
        if (!super || !refs.super || !refs.completion || !completion(e, refs.completion, super)) return false;
    }
    return descriptor(e, d, sym, &refs) && (!value || (rt_emit_builtin_record(e, d, l, LINK_SHARED) && rt_emit_value_witnesses(e, d))) &&
           metadata(e, d, full, table, sym, offsets, refs.completion != NULL) && accessor(e, refs.accessor, cache, full);
}
