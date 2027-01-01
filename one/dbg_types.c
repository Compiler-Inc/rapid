/*
 * dbg_types.c: one entry for each type that a variable of the file has. The name of an entry is the mangled type with a
 * `D` behind it, as the debugger expects. Shapes are those of the stock compiler: a struct in its module; around a type
 * with arguments an unnamed one that has the size, since the named one is only a declaration.
 */
#include "dbg.h"
#include "rec_conf.h"
#include "sym_priv.h"

#include <string.h>

enum { LANG_SWIFT = 0x1e, ATE_UNSIGNED = 7, POINTER_BYTES = 8 };

typedef struct Known {
    DebugEntry *entry, *constant;
} Known;

struct DbgTypes {
    OneCx *cx;
    DebugEntry *unit, *pointer;
    SymMap by_type;                  /* (type, signature): Known, or `nameless` */
    SymMap by_name;                  /* (interned name, size): Known */
    SymMap modules, parameters;      /* interned name: DebugEntry */
    Known nameless;
};

DbgTypes *dbg_types_new(OneCx *cx, DebugEntry *unit) {
    DbgTypes *t = ONE_NEW(cx->arena, DbgTypes);
    t->cx = cx;
    t->unit = unit;
    return t;
}

DebugEntry *dbg_entry(OneCx *cx, DebugEntry *parent, uint16_t tag, const DbgAttrs *a) {
    DebugEntry *e = ONE_NEW(cx->arena, DebugEntry);
    DebugAttribute *attributes = ONE_NEW_N(cx->arena, DebugAttribute, a->count + 1);
    memcpy(attributes, a->items, a->count * sizeof *attributes);
    e->tag = tag;
    e->attributes = attributes;
    e->attribute_count = a->count;
    if (parent) debug_entry_add(parent, e);
    return e;
}

/* The same text gives the same key. */
static SymKey name_key(const char *name, uint64_t size) {
    SymKey k = sym_key(name, (const void *)(uintptr_t)size, (uint32_t)strlen(name), 0);
    k.text = true;
    return k;
}

DebugEntry *dbg_module(DbgTypes *t, const char *name) {
    DebugEntry *known = (DebugEntry *)sym_map_get(&t->modules, name_key(name, 0));
    if (known) return known;
    DbgAttrs a = {0};
    dbg_string(&a, DBG_AT_name, name);
    known = dbg_entry(t->cx, t->unit, DBG_module, &a);
    sym_map_put(t->cx->arena, &t->modules, name_key(name, 0), known);
    return known;
}

/* An associated type is always written with its protocol: the reader has no signature at hand that would tell it. */
static const char *type_name(OneCx *cx, const Ty *ty, const GenSig *sig) {
    SymM *m = sym_begin(cx);
    m->facts = sig;
    if (ty_is(ty, TY_PACK)) {            /* a variable holds the addresses of the elements */
        if (!ty->as.pack.count) sym_put(m, "y");
        for (uint32_t i = 0; i < ty->as.pack.count; i++) {
            sym_put_type(m, ty->as.pack.elems[i], NULL);
            if (!i) sym_put(m, "_");
        }
        sym_put(m, "QSi");
    } else {
        sym_put_type(m, ty, NULL);
    }
    sym_put(m, "D");
    return sym_end(m);
}

static void swift_class(DbgAttrs *a) { dbg_number(a, DBG_AT_runtime_class, LANG_SWIFT); }

static void size_or_declaration(DbgAttrs *a, const TlInfo *info) {
    if (info) dbg_number(a, DBG_AT_byte_size, info->size);
    else dbg_flag(a, DBG_AT_declaration);
}

/* An unnamed struct with the size, whose only member is the declaration with the name and the arguments. */
static DebugEntry *with_arguments(DbgTypes *t, DebugEntry *place, const Ty *ty, const GenSig *sig, const char *name, const TlInfo *info) {
    DbgAttrs a = {0};
    size_or_declaration(&a, info);
    swift_class(&a);
    DebugEntry *whole = dbg_entry(t->cx, place, DBG_structure_type, &a);
    a = (DbgAttrs){0};
    dbg_string(&a, DBG_AT_name, name);
    dbg_flag(&a, DBG_AT_declaration);
    swift_class(&a);
    DebugEntry *named = dbg_entry(t->cx, place, DBG_structure_type, &a);
    a = (DbgAttrs){0};
    dbg_ref(&a, DBG_AT_type, named);
    dbg_number(&a, DBG_AT_data_member_location, 0);
    dbg_entry(t->cx, whole, DBG_member, &a);
    for (uint32_t i = 0; i < ty->as.nominal.arg_count; i++) {
        const DebugEntry *argument = dbg_type(t, ty->as.nominal.args[i], sig, false);
        if (!argument) continue;
        a = (DbgAttrs){0};
        dbg_ref(&a, DBG_AT_type, argument);
        dbg_entry(t->cx, named, DBG_template_type_parameter, &a);
    }
    return whole;
}

static DebugEntry *make(DbgTypes *t, const Ty *ty, const GenSig *sig, const char *name, const TlInfo *info) {
    OneCx *cx = t->cx;
    DbgAttrs a = {0};
    if (ty_is(ty, TY_NOMINAL)) {
        const Dcl *d = ty->as.nominal.decl;
        DebugEntry *place = dbg_module(t, sym_module_name(cx, d));
        if (ty->as.nominal.arg_count) return with_arguments(t, place, ty, sig, name, info);
        dbg_string(&a, DBG_AT_name, arena_copy_bytes(cx->arena, d->name.ptr, d->name.len));
        dbg_string(&a, DBG_AT_linkage_name, name);
        size_or_declaration(&a, info);
        swift_class(&a);
        return dbg_entry(cx, place, DBG_structure_type, &a);
    }
    if (ty_is(ty, TY_REF)) {
        const DebugEntry *object = dbg_type(t, ty->as.ref.type, sig, false);
        if (object) {
            dbg_ref(&a, DBG_AT_type, object);
            dbg_string(&a, DBG_AT_name, name);
            return dbg_entry(cx, t->unit, DBG_typedef, &a);
        }
    }
    dbg_string(&a, DBG_AT_name, name);
    if (ty_is(ty, TY_BUILTIN) && info && info->size) {
        dbg_number(&a, DBG_AT_encoding, ATE_UNSIGNED);
        dbg_number(&a, DBG_AT_byte_size, info->size);
        return dbg_entry(cx, t->unit, DBG_base_type, &a);
    }
    dbg_string(&a, DBG_AT_linkage_name, name);
    size_or_declaration(&a, info);
    swift_class(&a);
    return dbg_entry(cx, t->unit, DBG_structure_type, &a);
}

static Known *find(DbgTypes *t, const Ty *ty, const GenSig *sig) {
    OneCx *cx = t->cx;
    const SymKey key = sym_key(ty, ty->flags & (TY_HAS_PARAM | TY_HAS_ASSOC) ? sig : NULL, 0, 0);
    Known *known = (Known *)sym_map_get(&t->by_type, key);
    if (known) return known;
    /* What a `some` result of this file is may be seen in it, and that type has names to look at. */
    const Ty *behind = rec_look_behind(cx, ty, sig);
    if (behind && ty_known(behind)) ty = behind;
    const char *name = ty_known(ty) && !(ty->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)) ? type_name(cx, ty, sig) : NULL;
    if (!name) {
        sym_map_put(cx->arena, &t->by_type, key, &t->nameless);
        return &t->nameless;
    }
    const TlInfo *info = tl_info(cx, ty, sig);
    if (!info || !info->is.known || !info->fixed) info = NULL;
    const SymKey named = name_key(name, info ? 1 + (uint64_t)info->size : 0);
    known = (Known *)sym_map_get(&t->by_name, named);
    if (!known) {
        known = ONE_NEW(cx->arena, Known);
        sym_map_put(cx->arena, &t->by_name, named, known);
        known->entry = make(t, ty, sig, name, info);
    }
    sym_map_put(cx->arena, &t->by_type, key, known);
    return known;
}

const DebugEntry *dbg_type(DbgTypes *t, const Ty *ty, const GenSig *sig, bool constant) {
    Known *known = find(t, ty, sig);
    if (!constant || !known->entry) return known->entry;
    if (!known->constant) {
        DbgAttrs a = {0};
        dbg_ref(&a, DBG_AT_type, known->entry);
        known->constant = dbg_entry(t->cx, t->unit, DBG_const_type, &a);
    }
    return known->constant;
}

const DebugEntry *dbg_metadata_type(DbgTypes *t, const char *name) {
    DebugEntry *known = (DebugEntry *)sym_map_get(&t->parameters, name_key(name, 0));
    if (known) return known;
    if (!t->pointer) {
        DbgAttrs p = {0};
        dbg_string(&p, DBG_AT_name, "$sBpD");
        dbg_number(&p, DBG_AT_byte_size, POINTER_BYTES);
        t->pointer = dbg_entry(t->cx, t->unit, DBG_pointer_type, &p);
    }
    DbgAttrs a = {0};
    dbg_ref(&a, DBG_AT_type, t->pointer);
    dbg_string(&a, DBG_AT_name, name);
    known = dbg_entry(t->cx, dbg_module(t, "Builtin"), DBG_typedef, &a);
    sym_map_put(t->cx->arena, &t->parameters, name_key(name, 0), known);
    return known;
}
