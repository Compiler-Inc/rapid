#define _POSIX_C_SOURCE 200809L

#include "rapidmod.h"

#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static uint64_t fnv1a_init(void) {
    return 14695981039346656037ULL;
}

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t hash_u32(uint64_t h, uint32_t v) {
    return fnv1a_bytes(h, &v, sizeof(v));
}

static uint64_t hash_cstr(uint64_t h, const char *s) {
    if (!s) s = "";
    uint32_t len = (uint32_t)strlen(s);
    h = hash_u32(h, len);
    return fnv1a_bytes(h, s, len);
}

static uint64_t hash_name_key(const char *s) {
    if (!s) s = "";
    return fnv1a_bytes(fnv1a_init(), s, strlen(s));
}

static bool is_pow2(uint32_t x) {
    return x != 0 && (x & (x - 1u)) == 0;
}

static uint32_t next_pow2(size_t n) {
    uint32_t cap = 8;
    while ((size_t)cap < n * 2u) {
        if (cap >= (1u << 30)) break;
        cap <<= 1;
    }
    return cap;
}

static uint32_t align_up(uint32_t v, uint32_t align) {
    return (v + (align - 1u)) & ~(align - 1u);
}

static bool span_ok(size_t total, uint32_t off, uint64_t count, size_t elem_size) {
    if ((uint64_t)off > (uint64_t)total) return false;
    if (count && off < sizeof(RModHeader)) return false;
    if (elem_size > 1 && off % _Alignof(uint32_t) != 0) return false;
    if (count > 0 && elem_size > 0 && count > ((uint64_t)total - (uint64_t)off) / elem_size)
        return false;
    return true;
}

static const char *safe_cstr(const char *s) {
    return s ? s : "";
}

/* Layout counters are serialized as uint32_t. Account for every nested
 * array before hashing, allocating, or opening the destination file. */
typedef struct {
    size_t fields, cases, params, generics, reqs, witnesses, class_fields;
    size_t vtable, members, ext_params, view_props, remaining;
    uint32_t decl_cap;
} RModPlan;

static bool plan_records(RModPlan *p, const void *data, size_t n, size_t size, size_t *count) {
    if ((n && !data) || n > p->remaining / size) return false;
    p->remaining -= n * size;
    if (count) *count += n;
    return true;
}

static bool plan_members(RModPlan *p, const RMod2MemberSpec *members, size_t n) {
    if (!plan_records(p, members, n, sizeof(RMod2Member), &p->members)) return false;
    for (size_t i = 0; i < n; ++i) {
        const RMod2MemberSpec *m = &members[i];
        if (!plan_records(p, m->generics, m->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_records(p, m->params, m->param_count, sizeof(RModParam), &p->ext_params)) return false;
    }
    return true;
}

static bool plan_module(RModPlan *p, const RModSpec *s, const RMod2Spec *v) {
    if (!s) return false;
    *p = (RModPlan){.remaining = UINT32_MAX - sizeof(RModHeader)};
    if (!plan_records(p, s->imports, s->import_count, sizeof(uint32_t), NULL) ||
        !plan_records(p, s->structs, s->struct_count, sizeof(RModStruct), NULL) ||
        !plan_records(p, s->enums, s->enum_count, sizeof(RModEnum), NULL) ||
        !plan_records(p, s->funcs, s->func_count, sizeof(RModFunc), NULL) ||
        !plan_records(p, s->consts, s->const_count, sizeof(RModConst), NULL)) return false;
    size_t decls = s->struct_count + s->enum_count + s->func_count + s->const_count;
    if (v) {
        if (!plan_records(p, v, 1, sizeof(RMod2ExtHeader), NULL) ||
            !plan_records(p, v->protocols, v->protocol_count, sizeof(RMod2Protocol), &decls) ||
            !plan_records(p, v->classes, v->class_count, sizeof(RMod2Class), &decls) ||
            !plan_records(p, v->extensions, v->extension_count, sizeof(RMod2Extension), NULL) ||
            !plan_records(p, v->extra_witness_tables, v->extra_witness_table_count,
                          sizeof(RMod2WitnessTable), &p->witnesses)) return false;
        if (v->struct_meta && !plan_records(p, v->struct_meta, s->struct_count,
                                             sizeof(RMod2StructMeta), NULL)) return false;
        if (v->enum_meta && !plan_records(p, v->enum_meta, s->enum_count,
                                           sizeof(RMod2EnumMeta), NULL)) return false;
        if (v->func_meta && !plan_records(p, v->func_meta, s->func_count,
                                           sizeof(RMod2FuncMeta), NULL)) return false;
    }
    p->decl_cap = next_pow2(decls);
    if (p->decl_cap > p->remaining / sizeof(RModDeclRef)) return false;
    p->remaining -= (size_t)p->decl_cap * sizeof(RModDeclRef);

    for (size_t i = 0; i < s->struct_count; ++i) {
        const RModStructSpec *st = &s->structs[i];
        if (!plan_records(p, st->fields, st->field_count, sizeof(RModField), &p->fields)) return false;
        if (!v || !v->struct_meta) continue;
        const RMod2StructMetaSpec *m = &v->struct_meta[i];
        if (!plan_records(p, m->generics, m->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_records(p, m->view_props, m->view_prop_count, sizeof(RMod2ViewProp), &p->view_props) ||
            !plan_members(p, m->members, m->member_count)) return false;
    }
    for (size_t i = 0; i < s->enum_count; ++i) {
        const RModEnumSpec *e = &s->enums[i];
        if (!plan_records(p, e->cases, e->case_count, sizeof(RModEnumCase), &p->cases)) return false;
        if (!v || !v->enum_meta) continue;
        const RMod2EnumMetaSpec *m = &v->enum_meta[i];
        if (!plan_records(p, m->generics, m->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_members(p, m->members, m->member_count)) return false;
    }
    for (size_t i = 0; i < s->func_count; ++i) {
        const RModFuncSpec *f = &s->funcs[i];
        if (!plan_records(p, f->params, f->param_count, sizeof(RModParam), &p->params)) return false;
        if (!v || !v->func_meta) continue;
        const RMod2FuncMetaSpec *m = &v->func_meta[i];
        if (!plan_records(p, m->generics, m->generic_count, sizeof(RMod2GenericParam), &p->generics))
            return false;
    }
    if (!v) return true;
    for (size_t i = 0; i < v->protocol_count; ++i) {
        const RMod2ProtocolSpec *proto = &v->protocols[i];
        if (!plan_records(p, proto->generics, proto->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_records(p, proto->reqs, proto->req_count, sizeof(RMod2ProtoReq), &p->reqs) ||
            !plan_records(p, proto->witness_tables, proto->witness_table_count,
                          sizeof(RMod2WitnessTable), &p->witnesses)) return false;
        for (size_t j = 0; j < proto->req_count; ++j) {
            const RMod2ProtoReqSpec *r = &proto->reqs[j];
            if (!plan_records(p, r->generics, r->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
                !plan_records(p, r->params, r->param_count, sizeof(RModParam), &p->ext_params)) return false;
        }
    }
    for (size_t i = 0; i < v->class_count; ++i) {
        const RMod2ClassSpec *c = &v->classes[i];
        if (!plan_records(p, c->generics, c->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_records(p, c->fields, c->field_count, sizeof(RModField), &p->class_fields) ||
            !plan_records(p, c->vtable, c->vtable_count, sizeof(RMod2VTableEntry), &p->vtable)) return false;
        for (size_t j = 0; j < c->vtable_count; ++j) {
            const RMod2VTableEntrySpec *entry = &c->vtable[j];
            if (!plan_records(p, entry->generics, entry->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
                !plan_records(p, entry->params, entry->param_count, sizeof(RModParam), &p->ext_params)) return false;
        }
    }
    for (size_t i = 0; i < v->extension_count; ++i) {
        const RMod2ExtensionSpec *e = &v->extensions[i];
        if (!plan_records(p, e->generics, e->generic_count, sizeof(RMod2GenericParam), &p->generics) ||
            !plan_members(p, e->members, e->member_count)) return false;
    }
    return true;
}

/* ---------- Deterministic ABI content hashes ---------- */

static uint64_t hash_rmod1_body(uint64_t h, const RModSpec *spec) {
    h = hash_cstr(h, spec->module_name);
    h = hash_cstr(h, spec->platform);
    h = hash_cstr(h, spec->minos);

    h = hash_u32(h, (uint32_t)spec->import_count);
    for (size_t i = 0; i < spec->import_count; i++) {
        h = hash_cstr(h, spec->imports[i]);
    }

    h = hash_u32(h, (uint32_t)spec->struct_count);
    for (size_t i = 0; i < spec->struct_count; i++) {
        const RModStructSpec *s = &spec->structs[i];
        h = hash_cstr(h, s->name);
        h = hash_u32(h, s->size);
        h = hash_u32(h, s->align);
        h = hash_u32(h, s->stride);
        h = hash_u32(h, s->extra_inhabitants);
        h = hash_u32(h, s->flags);
        h = hash_cstr(h, s->vwt_sym);
        h = hash_cstr(h, s->nominal_sym);
        h = hash_cstr(h, s->metadata_sym);
        h = hash_cstr(h, s->conformances);
        h = hash_u32(h, (uint32_t)s->field_count);
        for (size_t j = 0; j < s->field_count; j++) {
            const RModFieldSpec *f = &s->fields[j];
            h = hash_cstr(h, f->name);
            h = hash_cstr(h, f->type);
            h = hash_u32(h, f->byte_offset);
            h = hash_u32(h, f->size);
            h = hash_u32(h, f->align);
            h = hash_u32(h, f->is_let ? 1u : 0u);
        }
    }

    h = hash_u32(h, (uint32_t)spec->enum_count);
    for (size_t i = 0; i < spec->enum_count; i++) {
        const RModEnumSpec *e = &spec->enums[i];
        h = hash_cstr(h, e->name);
        h = hash_cstr(h, e->raw_type);
        h = hash_u32(h, e->size);
        h = hash_u32(h, e->align);
        h = hash_u32(h, e->stride);
        h = hash_u32(h, e->extra_inhabitants);
        h = hash_u32(h, e->tag_kind);
        h = hash_u32(h, e->tag_byte_offset);
        h = hash_u32(h, e->tag_size);
        h = hash_u32(h, e->num_payload_cases);
        h = hash_u32(h, e->num_empty_cases);
        h = hash_u32(h, e->flags);
        h = hash_cstr(h, e->vwt_sym);
        h = hash_cstr(h, e->nominal_sym);
        h = hash_cstr(h, e->metadata_sym);
        h = hash_cstr(h, e->conformances);
        h = hash_u32(h, (uint32_t)e->case_count);
        for (size_t j = 0; j < e->case_count; j++) {
            const RModEnumCaseSpec *c = &e->cases[j];
            h = hash_cstr(h, c->name);
            h = hash_cstr(h, c->payload_type);
            h = hash_cstr(h, c->raw_value);
            h = hash_u32(h, c->tag);
            h = hash_u32(h, c->has_payload ? 1u : 0u);
            h = hash_u32(h, c->payload_size);
        }
    }

    h = hash_u32(h, (uint32_t)spec->func_count);
    for (size_t i = 0; i < spec->func_count; i++) {
        const RModFuncSpec *f = &spec->funcs[i];
        h = hash_cstr(h, f->name);
        h = hash_cstr(h, f->return_type);
        h = hash_cstr(h, f->mangled_sym);
        h = hash_u32(h, f->flags);
        h = hash_u32(h, (uint32_t)f->param_count);
        for (size_t j = 0; j < f->param_count; j++) {
            const RModParamSpec *p = &f->params[j];
            h = hash_cstr(h, p->label);
            h = hash_cstr(h, p->name);
            h = hash_cstr(h, p->type);
            h = hash_u32(h, p->flags);
        }
    }

    h = hash_u32(h, (uint32_t)spec->const_count);
    for (size_t i = 0; i < spec->const_count; i++) {
        const RModConstSpec *c = &spec->consts[i];
        h = hash_cstr(h, c->name);
        h = hash_cstr(h, c->type);
        h = hash_cstr(h, c->value);
        h = hash_cstr(h, c->mangled_sym);
        h = hash_u32(h, c->flags);
    }

    return h;
}

static uint64_t hash_v1_spec(const RModSpec *spec) {
    uint64_t h = fnv1a_init();
    h = hash_cstr(h, RMOD_MAGIC);
    h = hash_u32(h, RMOD_VERSION);
    return hash_rmod1_body(h, spec);
}

static uint64_t hash_generics(uint64_t h, const RMod2GenericParamSpec *gs, size_t count) {
    h = hash_u32(h, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        h = hash_cstr(h, gs[i].name);
        h = hash_cstr(h, gs[i].constraints);
        h = hash_u32(h, gs[i].flags);
    }
    return h;
}

static uint64_t hash_params(uint64_t h, const RModParamSpec *ps, size_t count) {
    h = hash_u32(h, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        h = hash_cstr(h, ps[i].label);
        h = hash_cstr(h, ps[i].name);
        h = hash_cstr(h, ps[i].type);
        h = hash_u32(h, ps[i].flags);
    }
    return h;
}

static uint64_t hash_members(uint64_t h, const RMod2MemberSpec *ms, size_t count) {
    h = hash_u32(h, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        const RMod2MemberSpec *m = &ms[i];
        h = hash_u32(h, m->kind);
        h = hash_cstr(h, m->name);
        h = hash_cstr(h, m->type_or_ret);
        h = hash_cstr(h, m->signature);
        h = hash_cstr(h, m->mangled_sym);
        h = hash_cstr(h, m->setter_sym);
        h = hash_cstr(h, m->value);
        h = hash_u32(h, m->flags);
        h = hash_generics(h, m->generics, m->generic_count);
        h = hash_cstr(h, m->where_clause);
        h = hash_params(h, m->params, m->param_count);
    }
    return h;
}

static int cmp_ext_spec(const void *a, const void *b) {
    const RMod2ExtensionSpec *ea = (const RMod2ExtensionSpec *)a;
    const RMod2ExtensionSpec *eb = (const RMod2ExtensionSpec *)b;
    int c = strcmp(safe_cstr(ea->extended_type), safe_cstr(eb->extended_type));
    if (c != 0) return c;
    c = strcmp(safe_cstr(ea->conformances), safe_cstr(eb->conformances));
    if (c != 0) return c;
    return strcmp(safe_cstr(ea->where_clause), safe_cstr(eb->where_clause));
}

static uint64_t hash_v2_spec(const RMod2Spec *spec) {
    uint64_t h = fnv1a_init();
    h = hash_cstr(h, RMOD2_MAGIC);
    h = hash_u32(h, RMOD2_VERSION);
    h = hash_rmod1_body(h, &spec->base);

    h = hash_u32(h, spec->struct_meta ? (uint32_t)spec->base.struct_count : 0u);
    if (spec->struct_meta) {
        for (size_t i = 0; i < spec->base.struct_count; i++) {
            const RMod2StructMetaSpec *sm = &spec->struct_meta[i];
            h = hash_u32(h, sm->swift_flags);
            h = hash_generics(h, sm->generics, sm->generic_count);
            h = hash_cstr(h, sm->where_clause);
            h = hash_members(h, sm->members, sm->member_count);
            h = hash_u32(h, (uint32_t)sm->view_prop_count);
            for (size_t j = 0; j < sm->view_prop_count; j++) {
                const RMod2ViewPropSpec *vp = &sm->view_props[j];
                h = hash_cstr(h, vp->name);
                h = hash_cstr(h, vp->type);
                h = hash_cstr(h, vp->wrapper_name);
                h = hash_u32(h, vp->byte_offset);
                h = hash_u32(h, vp->size);
                h = hash_u32(h, vp->align);
                h = hash_u32(h, vp->wrapper_kind);
                h = hash_u32(h, vp->is_let ? 1u : 0u);
            }
        }
    }

    h = hash_u32(h, spec->enum_meta ? (uint32_t)spec->base.enum_count : 0u);
    if (spec->enum_meta) {
        for (size_t i = 0; i < spec->base.enum_count; i++) {
            const RMod2EnumMetaSpec *em = &spec->enum_meta[i];
            h = hash_u32(h, em->swift_flags);
            h = hash_generics(h, em->generics, em->generic_count);
            h = hash_cstr(h, em->where_clause);
            h = hash_members(h, em->members, em->member_count);
        }
    }

    h = hash_u32(h, spec->func_meta ? (uint32_t)spec->base.func_count : 0u);
    if (spec->func_meta) {
        for (size_t i = 0; i < spec->base.func_count; i++) {
            const RMod2FuncMetaSpec *fm = &spec->func_meta[i];
            h = hash_u32(h, fm->swift_flags);
            h = hash_generics(h, fm->generics, fm->generic_count);
            h = hash_cstr(h, fm->where_clause);
            h = hash_cstr(h, fm->throws_type);
        }
    }

    h = hash_u32(h, (uint32_t)spec->protocol_count);
    for (size_t i = 0; i < spec->protocol_count; i++) {
        const RMod2ProtocolSpec *p = &spec->protocols[i];
        h = hash_cstr(h, p->name);
        h = hash_cstr(h, p->inherited);
        h = hash_cstr(h, p->associated_types);
        h = hash_cstr(h, p->descriptor_sym);
        h = hash_cstr(h, p->where_clause);
        h = hash_u32(h, p->flags);
        h = hash_generics(h, p->generics, p->generic_count);
        h = hash_u32(h, (uint32_t)p->req_count);
        for (size_t j = 0; j < p->req_count; j++) {
            const RMod2ProtoReqSpec *r = &p->reqs[j];
            h = hash_u32(h, r->kind);
            h = hash_cstr(h, r->name);
            h = hash_cstr(h, r->signature);
            h = hash_cstr(h, r->return_type);
            h = hash_cstr(h, r->req_sym);
            h = hash_u32(h, r->flags);
            h = hash_generics(h, r->generics, r->generic_count);
            h = hash_cstr(h, r->where_clause);
            h = hash_params(h, r->params, r->param_count);
        }
        h = hash_u32(h, (uint32_t)p->witness_table_count);
        for (size_t j = 0; j < p->witness_table_count; j++) {
            const RMod2WitnessTableSpec *wt = &p->witness_tables[j];
            h = hash_cstr(h, wt->conforming_type);
            h = hash_cstr(h, wt->protocol_name);
            h = hash_cstr(h, wt->symbol);
            h = hash_cstr(h, wt->where_clause);
            h = hash_u32(h, wt->flags);
        }
    }

    h = hash_u32(h, (uint32_t)spec->class_count);
    for (size_t i = 0; i < spec->class_count; i++) {
        const RMod2ClassSpec *c = &spec->classes[i];
        h = hash_cstr(h, c->name);
        h = hash_cstr(h, c->superclass);
        h = hash_cstr(h, c->conformances);
        h = hash_cstr(h, c->nominal_sym);
        h = hash_cstr(h, c->metadata_sym);
        h = hash_u32(h, c->class_size);
        h = hash_u32(h, c->class_align);
        h = hash_u32(h, c->flags);
        h = hash_generics(h, c->generics, c->generic_count);
        h = hash_cstr(h, c->where_clause);
        h = hash_u32(h, (uint32_t)c->field_count);
        for (size_t j = 0; j < c->field_count; j++) {
            const RModFieldSpec *f = &c->fields[j];
            h = hash_cstr(h, f->name);
            h = hash_cstr(h, f->type);
            h = hash_u32(h, f->byte_offset);
            h = hash_u32(h, f->size);
            h = hash_u32(h, f->align);
            h = hash_u32(h, f->is_let ? 1u : 0u);
        }
        h = hash_u32(h, (uint32_t)c->vtable_count);
        for (size_t j = 0; j < c->vtable_count; j++) {
            const RMod2VTableEntrySpec *v = &c->vtable[j];
            h = hash_u32(h, v->slot_index);
            h = hash_u32(h, v->kind);
            h = hash_cstr(h, v->name);
            h = hash_cstr(h, v->signature);
            h = hash_cstr(h, v->return_type);
            h = hash_cstr(h, v->mangled_sym);
            h = hash_u32(h, v->flags);
            h = hash_generics(h, v->generics, v->generic_count);
            h = hash_params(h, v->params, v->param_count);
        }
    }

    h = hash_u32(h, (uint32_t)spec->extension_count);
    for (size_t i = 0; i < spec->extension_count; i++) {
        const RMod2ExtensionSpec *e = &spec->extensions[i];
        h = hash_cstr(h, e->extended_type);
        h = hash_cstr(h, e->conformances);
        h = hash_cstr(h, e->where_clause);
        h = hash_u32(h, e->flags);
        h = hash_generics(h, e->generics, e->generic_count);
        h = hash_members(h, e->members, e->member_count);
    }

    h = hash_u32(h, (uint32_t)spec->extra_witness_table_count);
    for (size_t i = 0; i < spec->extra_witness_table_count; i++) {
        const RMod2WitnessTableSpec *wt = &spec->extra_witness_tables[i];
        h = hash_cstr(h, wt->conforming_type);
        h = hash_cstr(h, wt->protocol_name);
        h = hash_cstr(h, wt->symbol);
        h = hash_cstr(h, wt->where_clause);
        h = hash_u32(h, wt->flags);
    }

    return h;
}

uint64_t rmod_compute_hash(const RModSpec *spec) {
    RModPlan plan;
    return plan_module(&plan, spec, NULL) ? hash_v1_spec(spec) : 0;
}

uint64_t rmod2_compute_hash(const RMod2Spec *spec) {
    RModPlan plan;
    return spec && plan_module(&plan, &spec->base, spec) ? hash_v2_spec(spec) : 0;
}

/* ---------- String interner for writer ---------- */

typedef struct StrPool {
    char     *data;
    uint32_t  len;
    uint32_t  cap;
    uint32_t *ht;      /* stores strtab offset; RMOD_EMPTY_SLOT = empty */
    uint32_t  ht_cap;
    uint32_t  ht_used;
} StrPool;

static bool strpool_init(StrPool *sp) {
    memset(sp, 0, sizeof(*sp));
    sp->cap = 256;
    sp->data = (char *)malloc(sp->cap);
    sp->ht_cap = 64;
    sp->ht = (uint32_t *)malloc(sp->ht_cap * sizeof(uint32_t));
    if (!sp->data || !sp->ht) {
        free(sp->data);
        free(sp->ht);
        memset(sp, 0, sizeof(*sp));
        return false;
    }
    sp->data[0] = '\0';
    sp->len = 1;
    for (uint32_t i = 0; i < sp->ht_cap; i++) sp->ht[i] = RMOD_EMPTY_SLOT;
    return true;
}

static void strpool_free(StrPool *sp) {
    free(sp->data);
    free(sp->ht);
    memset(sp, 0, sizeof(*sp));
}

static bool strpool_grow_ht(StrPool *sp) {
    if (sp->ht_cap > UINT32_MAX / 2u) return false;
    uint32_t new_cap = sp->ht_cap * 2u;
    uint32_t *nht = (uint32_t *)malloc(new_cap * sizeof(uint32_t));
    if (!nht) return false;
    for (uint32_t i = 0; i < new_cap; i++) nht[i] = RMOD_EMPTY_SLOT;
    uint32_t mask = new_cap - 1u;
    for (uint32_t i = 0; i < sp->ht_cap; i++) {
        uint32_t off = sp->ht[i];
        if (off == RMOD_EMPTY_SLOT) continue;
        uint32_t idx = (uint32_t)hash_name_key(sp->data + off) & mask;
        while (nht[idx] != RMOD_EMPTY_SLOT) idx = (idx + 1u) & mask;
        nht[idx] = off;
    }
    free(sp->ht);
    sp->ht = nht;
    sp->ht_cap = new_cap;
    return true;
}

static uint32_t strpool_intern(StrPool *sp, const char *s, bool *ok) {
    if (!s || s[0] == '\0') return 0;
    size_t slen = strlen(s);
    if (sp->ht_used * 2u >= sp->ht_cap) {
        if (!strpool_grow_ht(sp)) { *ok = false; return 0; }
    }
    uint64_t h = hash_name_key(s);
    uint32_t mask = sp->ht_cap - 1u;
    uint32_t idx = (uint32_t)h & mask;
    for (;;) {
        uint32_t off = sp->ht[idx];
        if (off == RMOD_EMPTY_SLOT) break;
        if (strcmp(sp->data + off, s) == 0) return off;
        idx = (idx + 1u) & mask;
    }
    if (slen >= UINT32_MAX - sp->len) { *ok = false; return 0; }
    uint32_t needed = sp->len + (uint32_t)slen + 1u;
    if (needed > sp->cap) {
        uint32_t ncap = sp->cap;
        while (ncap < needed) ncap = ncap > UINT32_MAX / 2u ? UINT32_MAX : ncap * 2u;
        char *ndata = (char *)realloc(sp->data, ncap);
        if (!ndata) { *ok = false; return 0; }
        sp->data = ndata;
        sp->cap = ncap;
    }
    uint32_t off = sp->len;
    memcpy(sp->data + off, s, slen + 1u);
    sp->len += (uint32_t)(slen + 1u);
    sp->ht[idx] = off;
    sp->ht_used++;
    return off;
}

/* ---------- Writer helpers ---------- */

static void decl_ht_insert(RModDeclRef *ht, uint32_t cap, const char *strtab,
                           uint32_t name_off, uint32_t kind, uint32_t index) {
    uint64_t h = hash_name_key(strtab + name_off);
    uint32_t mask = cap - 1u;
    uint32_t idx = (uint32_t)h & mask;
    while (ht[idx].name_off != RMOD_EMPTY_SLOT) {
        idx = (idx + 1u) & mask;
    }
    ht[idx].name_off = name_off;
    ht[idx].kind     = kind;
    ht[idx].index    = index;
    ht[idx].hash_hi  = (uint32_t)(h >> 32);
}

static bool write_zeros(FILE *fp, size_t n) {
    static const uint8_t z[16] = {0};
    while (n > 0) {
        size_t chunk = n > sizeof(z) ? sizeof(z) : n;
        if (fwrite(z, 1, chunk, fp) != chunk) return false;
        n -= chunk;
    }
    return true;
}

static void emit_generics(RMod2GenericParam *out, uint32_t *cursor, StrPool *sp,
                          uint32_t owner_kind, uint32_t owner_index,
                          const RMod2GenericParamSpec *gs, size_t count,
                          uint32_t *out_start, uint32_t *out_count, bool *ok) {
    *out_start = *cursor;
    *out_count = (uint32_t)count;
    for (size_t i = 0; i < count && *ok; i++) {
        RMod2GenericParam *d = &out[(*cursor)++];
        d->owner_kind      = owner_kind;
        d->owner_index     = owner_index;
        d->param_index     = (uint32_t)i;
        d->name_off        = strpool_intern(sp, gs[i].name, ok);
        d->constraints_off = strpool_intern(sp, gs[i].constraints, ok);
        d->flags           = gs[i].flags;
    }
}

static void emit_params(RModParam *out, uint32_t *cursor, StrPool *sp,
                        const RModParamSpec *ps, size_t count,
                        uint32_t *out_start, uint32_t *out_count, bool *ok) {
    *out_start = *cursor;
    *out_count = (uint32_t)count;
    for (size_t i = 0; i < count && *ok; i++) {
        RModParam *d = &out[(*cursor)++];
        d->label_off = strpool_intern(sp, ps[i].label, ok);
        d->name_off  = strpool_intern(sp, ps[i].name, ok);
        d->type_off  = strpool_intern(sp, ps[i].type, ok);
        d->flags     = ps[i].flags;
    }
}

static void emit_members(RMod2Member *out, uint32_t *m_cur,
                         RMod2GenericParam *g_out, uint32_t *g_cur,
                         RModParam *p_out, uint32_t *p_cur,
                         StrPool *sp, const RMod2MemberSpec *ms, size_t count,
                         uint32_t *out_start, uint32_t *out_count, bool *ok) {
    *out_start = *m_cur;
    *out_count = (uint32_t)count;
    for (size_t i = 0; i < count && *ok; i++) {
        uint32_t mi = (*m_cur)++;
        const RMod2MemberSpec *sm = &ms[i];
        RMod2Member *dm = &out[mi];
        dm->kind             = sm->kind;
        dm->name_off         = strpool_intern(sp, sm->name, ok);
        dm->type_or_ret_off  = strpool_intern(sp, sm->type_or_ret, ok);
        dm->signature_off    = strpool_intern(sp, sm->signature, ok);
        dm->mangled_sym_off  = strpool_intern(sp, sm->mangled_sym, ok);
        dm->setter_sym_off   = strpool_intern(sp, sm->setter_sym, ok);
        dm->value_off        = strpool_intern(sp, sm->value, ok);
        dm->flags            = sm->flags;
        dm->where_clause_off = strpool_intern(sp, sm->where_clause, ok);
        emit_generics(g_out, g_cur, sp, RMOD2_OWNER_MEMBER, mi,
                      sm->generics, sm->generic_count,
                      &dm->generic_start, &dm->generic_count, ok);
        emit_params(p_out, p_cur, sp, sm->params, sm->param_count,
                    &dm->param_start, &dm->param_count, ok);
    }
}

static int rmod_write_internal(const char *path, const RModSpec *spec, const RMod2Spec *v2) {
    RModPlan plan;
    if (!path || !plan_module(&plan, spec, v2)) return -1;

    StrPool sp;
    if (!strpool_init(&sp)) return -1;

    bool ok = true;
    int rc = -1;

    size_t total_fields = plan.fields, total_cases = plan.cases, total_params = plan.params;

    uint32_t *imports = spec->import_count ? (uint32_t *)calloc(spec->import_count, sizeof(*imports)) : NULL;
    RModStruct *structs = spec->struct_count ? (RModStruct *)calloc(spec->struct_count, sizeof(*structs)) : NULL;
    RModField *fields = total_fields ? (RModField *)calloc(total_fields, sizeof(*fields)) : NULL;
    RModEnum *enums = spec->enum_count ? (RModEnum *)calloc(spec->enum_count, sizeof(*enums)) : NULL;
    RModEnumCase *cases = total_cases ? (RModEnumCase *)calloc(total_cases, sizeof(*cases)) : NULL;
    RModFunc *funcs = spec->func_count ? (RModFunc *)calloc(spec->func_count, sizeof(*funcs)) : NULL;
    RModParam *params = total_params ? (RModParam *)calloc(total_params, sizeof(*params)) : NULL;
    RModConst *consts = spec->const_count ? (RModConst *)calloc(spec->const_count, sizeof(*consts)) : NULL;

    /* RMOD2 counts & buffers */
    size_t n_smeta = (v2 && v2->struct_meta) ? spec->struct_count : 0;
    size_t n_emeta = (v2 && v2->enum_meta) ? spec->enum_count : 0;
    size_t n_fmeta = (v2 && v2->func_meta) ? spec->func_count : 0;
    size_t n_protos = v2 ? v2->protocol_count : 0;
    size_t n_classes = v2 ? v2->class_count : 0;
    size_t n_exts = v2 ? v2->extension_count : 0;
    size_t n_generics = plan.generics, n_preqs = plan.reqs, n_wts = plan.witnesses;
    size_t n_cfields = plan.class_fields, n_vtable = plan.vtable;
    size_t n_members = plan.members, n_eparams = plan.ext_params, n_vprops = plan.view_props;

    RMod2ExtensionSpec *sorted_exts = NULL;
    RMod2GenericParam  *gparams = NULL;
    RMod2StructMeta    *smeta   = NULL;
    RMod2EnumMeta      *emeta   = NULL;
    RMod2FuncMeta      *fmeta   = NULL;
    RMod2Protocol      *protos  = NULL;
    RMod2ProtoReq      *preqs   = NULL;
    RMod2WitnessTable  *wts     = NULL;
    RMod2Class         *classes = NULL;
    RModField          *cfields = NULL;
    RMod2VTableEntry   *vtable  = NULL;
    RMod2Extension     *exts    = NULL;
    RMod2Member        *members = NULL;
    RModParam          *eparams = NULL;
    RMod2ViewProp      *vprops  = NULL;
    RModDeclRef        *decl_ht = NULL;

    if (n_exts > 0) {
        sorted_exts = (RMod2ExtensionSpec *)malloc(n_exts * sizeof(*sorted_exts));
        if (!sorted_exts) goto cleanup;
        memcpy(sorted_exts, v2->extensions, n_exts * sizeof(*sorted_exts));
        qsort(sorted_exts, n_exts, sizeof(*sorted_exts), cmp_ext_spec);
    }

    gparams = n_generics ? (RMod2GenericParam *)calloc(n_generics, sizeof(*gparams)) : NULL;
    smeta   = n_smeta ? (RMod2StructMeta *)calloc(n_smeta, sizeof(*smeta)) : NULL;
    emeta   = n_emeta ? (RMod2EnumMeta *)calloc(n_emeta, sizeof(*emeta)) : NULL;
    fmeta   = n_fmeta ? (RMod2FuncMeta *)calloc(n_fmeta, sizeof(*fmeta)) : NULL;
    protos  = n_protos ? (RMod2Protocol *)calloc(n_protos, sizeof(*protos)) : NULL;
    preqs   = n_preqs ? (RMod2ProtoReq *)calloc(n_preqs, sizeof(*preqs)) : NULL;
    wts     = n_wts ? (RMod2WitnessTable *)calloc(n_wts, sizeof(*wts)) : NULL;
    classes = n_classes ? (RMod2Class *)calloc(n_classes, sizeof(*classes)) : NULL;
    cfields = n_cfields ? (RModField *)calloc(n_cfields, sizeof(*cfields)) : NULL;
    vtable  = n_vtable ? (RMod2VTableEntry *)calloc(n_vtable, sizeof(*vtable)) : NULL;
    exts    = n_exts ? (RMod2Extension *)calloc(n_exts, sizeof(*exts)) : NULL;
    members = n_members ? (RMod2Member *)calloc(n_members, sizeof(*members)) : NULL;
    eparams = n_eparams ? (RModParam *)calloc(n_eparams, sizeof(*eparams)) : NULL;
    vprops  = n_vprops ? (RMod2ViewProp *)calloc(n_vprops, sizeof(*vprops)) : NULL;

    uint32_t decl_ht_cap = plan.decl_cap;
    decl_ht = (RModDeclRef *)malloc(decl_ht_cap * sizeof(*decl_ht));

    if ((spec->import_count && !imports) ||
        (spec->struct_count && !structs) ||
        (total_fields && !fields) ||
        (spec->enum_count && !enums) ||
        (total_cases && !cases) ||
        (spec->func_count && !funcs) ||
        (total_params && !params) ||
        (spec->const_count && !consts) ||
        (n_generics && !gparams) ||
        (n_smeta && !smeta) ||
        (n_emeta && !emeta) ||
        (n_fmeta && !fmeta) ||
        (n_protos && !protos) ||
        (n_preqs && !preqs) ||
        (n_wts && !wts) ||
        (n_classes && !classes) ||
        (n_cfields && !cfields) ||
        (n_vtable && !vtable) ||
        (n_exts && !exts) ||
        (n_members && !members) ||
        (n_eparams && !eparams) ||
        (n_vprops && !vprops) ||
        !decl_ht) {
        goto cleanup;
    }

    for (uint32_t i = 0; i < decl_ht_cap; i++) {
        decl_ht[i].name_off = RMOD_EMPTY_SLOT;
        decl_ht[i].kind     = RMOD_DECL_NONE;
        decl_ht[i].index    = 0;
        decl_ht[i].hash_hi  = 0;
    }

    RModHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    if (v2) {
        memcpy(hdr.magic, RMOD2_MAGIC, 5);
        hdr.version      = RMOD2_VERSION;
        hdr.content_hash = hash_v2_spec(v2);
    } else {
        memcpy(hdr.magic, RMOD_MAGIC, 5);
        hdr.version      = RMOD_VERSION;
        hdr.content_hash = hash_v1_spec(spec);
    }
    hdr.mod_name_off = strpool_intern(&sp, spec->module_name, &ok);
    hdr.platform_off = strpool_intern(&sp, spec->platform, &ok);
    hdr.minos_off    = strpool_intern(&sp, spec->minos, &ok);

    for (size_t i = 0; i < spec->import_count && ok; i++) {
        imports[i] = strpool_intern(&sp, spec->imports[i], &ok);
    }

    uint32_t fi = 0;
    for (size_t i = 0; i < spec->struct_count && ok; i++) {
        const RModStructSpec *ss = &spec->structs[i];
        RModStruct *ds = &structs[i];
        ds->name_off          = strpool_intern(&sp, ss->name, &ok);
        ds->size              = ss->size;
        ds->align             = ss->align;
        ds->stride            = ss->stride;
        ds->extra_inhabitants = ss->extra_inhabitants;
        ds->flags             = ss->flags;
        ds->vwt_sym_off       = strpool_intern(&sp, ss->vwt_sym, &ok);
        ds->nominal_sym_off   = strpool_intern(&sp, ss->nominal_sym, &ok);
        ds->metadata_sym_off  = strpool_intern(&sp, ss->metadata_sym, &ok);
        ds->conformances_off  = strpool_intern(&sp, ss->conformances, &ok);
        ds->field_start       = fi;
        ds->field_count       = (uint32_t)ss->field_count;
        for (size_t j = 0; j < ss->field_count && ok; j++) {
            const RModFieldSpec *sf = &ss->fields[j];
            RModField *df = &fields[fi++];
            df->name_off    = strpool_intern(&sp, sf->name, &ok);
            df->type_off    = strpool_intern(&sp, sf->type, &ok);
            df->byte_offset = sf->byte_offset;
            df->size        = sf->size;
            df->align       = sf->align;
            df->is_let      = sf->is_let ? 1u : 0u;
        }
    }

    uint32_t ci = 0;
    for (size_t i = 0; i < spec->enum_count && ok; i++) {
        const RModEnumSpec *se = &spec->enums[i];
        RModEnum *de = &enums[i];
        de->name_off          = strpool_intern(&sp, se->name, &ok);
        de->raw_type_off      = strpool_intern(&sp, se->raw_type, &ok);
        de->size              = se->size;
        de->align             = se->align;
        de->stride            = se->stride;
        de->extra_inhabitants = se->extra_inhabitants;
        de->tag_kind          = se->tag_kind;
        de->tag_byte_offset   = se->tag_byte_offset;
        de->tag_size          = se->tag_size;
        de->num_payload_cases = se->num_payload_cases;
        de->num_empty_cases   = se->num_empty_cases;
        de->flags             = se->flags;
        de->vwt_sym_off       = strpool_intern(&sp, se->vwt_sym, &ok);
        de->nominal_sym_off   = strpool_intern(&sp, se->nominal_sym, &ok);
        de->metadata_sym_off  = strpool_intern(&sp, se->metadata_sym, &ok);
        de->conformances_off  = strpool_intern(&sp, se->conformances, &ok);
        de->case_start        = ci;
        de->case_count        = (uint32_t)se->case_count;
        for (size_t j = 0; j < se->case_count && ok; j++) {
            const RModEnumCaseSpec *sc = &se->cases[j];
            RModEnumCase *dc = &cases[ci++];
            dc->name_off         = strpool_intern(&sp, sc->name, &ok);
            dc->payload_type_off = strpool_intern(&sp, sc->payload_type, &ok);
            dc->raw_value_off    = strpool_intern(&sp, sc->raw_value, &ok);
            dc->tag              = sc->tag;
            dc->has_payload      = sc->has_payload ? 1u : 0u;
            dc->payload_size     = sc->payload_size;
        }
    }

    uint32_t pi = 0;
    for (size_t i = 0; i < spec->func_count && ok; i++) {
        const RModFuncSpec *sf = &spec->funcs[i];
        RModFunc *df = &funcs[i];
        df->name_off        = strpool_intern(&sp, sf->name, &ok);
        df->return_type_off = strpool_intern(&sp, sf->return_type, &ok);
        df->mangled_sym_off = strpool_intern(&sp, sf->mangled_sym, &ok);
        df->flags           = sf->flags;
        df->param_start     = pi;
        df->param_count     = (uint32_t)sf->param_count;
        for (size_t j = 0; j < sf->param_count && ok; j++) {
            const RModParamSpec *sp_in = &sf->params[j];
            RModParam *dp = &params[pi++];
            dp->label_off = strpool_intern(&sp, sp_in->label, &ok);
            dp->name_off  = strpool_intern(&sp, sp_in->name, &ok);
            dp->type_off  = strpool_intern(&sp, sp_in->type, &ok);
            dp->flags     = sp_in->flags;
        }
    }

    for (size_t i = 0; i < spec->const_count && ok; i++) {
        const RModConstSpec *sc = &spec->consts[i];
        RModConst *dc = &consts[i];
        dc->name_off        = strpool_intern(&sp, sc->name, &ok);
        dc->type_off        = strpool_intern(&sp, sc->type, &ok);
        dc->value_off       = strpool_intern(&sp, sc->value, &ok);
        dc->mangled_sym_off = strpool_intern(&sp, sc->mangled_sym, &ok);
        dc->flags           = sc->flags;
    }

    /* Populate RMOD2 extension records */
    if (v2 && ok) {
        uint32_t g_cur = 0, pr_cur = 0, wt_cur = 0, cf_cur = 0;
        uint32_t vt_cur = 0, m_cur = 0, ep_cur = 0, vp_cur = 0;

        for (size_t i = 0; i < n_smeta && ok; i++) {
            const RMod2StructMetaSpec *sm = &v2->struct_meta[i];
            RMod2StructMeta *dm = &smeta[i];
            dm->swift_flags      = sm->swift_flags;
            dm->where_clause_off = strpool_intern(&sp, sm->where_clause, &ok);
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_STRUCT, (uint32_t)i,
                          sm->generics, sm->generic_count,
                          &dm->generic_start, &dm->generic_count, &ok);
            emit_members(members, &m_cur, gparams, &g_cur, eparams, &ep_cur,
                         &sp, sm->members, sm->member_count,
                         &dm->member_start, &dm->member_count, &ok);
            dm->view_prop_start = vp_cur;
            dm->view_prop_count = (uint32_t)sm->view_prop_count;
            for (size_t j = 0; j < sm->view_prop_count && ok; j++) {
                const RMod2ViewPropSpec *svp = &sm->view_props[j];
                RMod2ViewProp *dvp = &vprops[vp_cur++];
                dvp->name_off         = strpool_intern(&sp, svp->name, &ok);
                dvp->type_off         = strpool_intern(&sp, svp->type, &ok);
                dvp->wrapper_name_off = strpool_intern(&sp, svp->wrapper_name, &ok);
                dvp->byte_offset      = svp->byte_offset;
                dvp->size             = svp->size;
                dvp->align            = svp->align;
                dvp->wrapper_kind     = svp->wrapper_kind;
                dvp->is_let           = svp->is_let ? 1u : 0u;
            }
        }

        for (size_t i = 0; i < n_emeta && ok; i++) {
            const RMod2EnumMetaSpec *em = &v2->enum_meta[i];
            RMod2EnumMeta *dm = &emeta[i];
            dm->swift_flags      = em->swift_flags;
            dm->where_clause_off = strpool_intern(&sp, em->where_clause, &ok);
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_ENUM, (uint32_t)i,
                          em->generics, em->generic_count,
                          &dm->generic_start, &dm->generic_count, &ok);
            emit_members(members, &m_cur, gparams, &g_cur, eparams, &ep_cur,
                         &sp, em->members, em->member_count,
                         &dm->member_start, &dm->member_count, &ok);
        }

        for (size_t i = 0; i < n_fmeta && ok; i++) {
            const RMod2FuncMetaSpec *fm = &v2->func_meta[i];
            RMod2FuncMeta *dm = &fmeta[i];
            dm->swift_flags      = fm->swift_flags;
            dm->where_clause_off = strpool_intern(&sp, fm->where_clause, &ok);
            dm->throws_type_off  = strpool_intern(&sp, fm->throws_type, &ok);
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_FUNC, (uint32_t)i,
                          fm->generics, fm->generic_count,
                          &dm->generic_start, &dm->generic_count, &ok);
        }

        for (size_t i = 0; i < n_protos && ok; i++) {
            const RMod2ProtocolSpec *sp_in = &v2->protocols[i];
            RMod2Protocol *dp = &protos[i];
            dp->name_off             = strpool_intern(&sp, sp_in->name, &ok);
            dp->inherited_off        = strpool_intern(&sp, sp_in->inherited, &ok);
            dp->associated_types_off = strpool_intern(&sp, sp_in->associated_types, &ok);
            dp->descriptor_sym_off   = strpool_intern(&sp, sp_in->descriptor_sym, &ok);
            dp->where_clause_off     = strpool_intern(&sp, sp_in->where_clause, &ok);
            dp->flags                = sp_in->flags;
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_PROTOCOL, (uint32_t)i,
                          sp_in->generics, sp_in->generic_count,
                          &dp->generic_start, &dp->generic_count, &ok);
            dp->req_start = pr_cur;
            dp->req_count = (uint32_t)sp_in->req_count;
            for (size_t j = 0; j < sp_in->req_count && ok; j++) {
                uint32_t pri = pr_cur++;
                const RMod2ProtoReqSpec *sr = &sp_in->reqs[j];
                RMod2ProtoReq *dr = &preqs[pri];
                dr->kind             = sr->kind;
                dr->name_off         = strpool_intern(&sp, sr->name, &ok);
                dr->signature_off    = strpool_intern(&sp, sr->signature, &ok);
                dr->return_type_off  = strpool_intern(&sp, sr->return_type, &ok);
                dr->req_sym_off      = strpool_intern(&sp, sr->req_sym, &ok);
                dr->flags            = sr->flags;
                dr->where_clause_off = strpool_intern(&sp, sr->where_clause, &ok);
                emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_PROTO_REQ, pri,
                              sr->generics, sr->generic_count,
                              &dr->generic_start, &dr->generic_count, &ok);
                emit_params(eparams, &ep_cur, &sp, sr->params, sr->param_count,
                            &dr->param_start, &dr->param_count, &ok);
            }
            dp->wt_start = wt_cur;
            dp->wt_count = (uint32_t)sp_in->witness_table_count;
            for (size_t j = 0; j < sp_in->witness_table_count && ok; j++) {
                const RMod2WitnessTableSpec *swt = &sp_in->witness_tables[j];
                RMod2WitnessTable *dwt = &wts[wt_cur++];
                dwt->conforming_type_off = strpool_intern(&sp, swt->conforming_type, &ok);
                dwt->protocol_name_off   = strpool_intern(&sp, swt->protocol_name, &ok);
                dwt->symbol_off          = strpool_intern(&sp, swt->symbol, &ok);
                dwt->where_clause_off    = strpool_intern(&sp, swt->where_clause, &ok);
                dwt->flags               = swt->flags;
            }
        }

        for (size_t i = 0; i < v2->extra_witness_table_count && ok; i++) {
            const RMod2WitnessTableSpec *swt = &v2->extra_witness_tables[i];
            RMod2WitnessTable *dwt = &wts[wt_cur++];
            dwt->conforming_type_off = strpool_intern(&sp, swt->conforming_type, &ok);
            dwt->protocol_name_off   = strpool_intern(&sp, swt->protocol_name, &ok);
            dwt->symbol_off          = strpool_intern(&sp, swt->symbol, &ok);
            dwt->where_clause_off    = strpool_intern(&sp, swt->where_clause, &ok);
            dwt->flags               = swt->flags;
        }

        for (size_t i = 0; i < n_classes && ok; i++) {
            const RMod2ClassSpec *sc = &v2->classes[i];
            RMod2Class *dc = &classes[i];
            dc->name_off         = strpool_intern(&sp, sc->name, &ok);
            dc->superclass_off   = strpool_intern(&sp, sc->superclass, &ok);
            dc->conformances_off = strpool_intern(&sp, sc->conformances, &ok);
            dc->nominal_sym_off  = strpool_intern(&sp, sc->nominal_sym, &ok);
            dc->metadata_sym_off = strpool_intern(&sp, sc->metadata_sym, &ok);
            dc->class_size       = sc->class_size;
            dc->class_align      = sc->class_align;
            dc->flags            = sc->flags;
            dc->where_clause_off = strpool_intern(&sp, sc->where_clause, &ok);
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_CLASS, (uint32_t)i,
                          sc->generics, sc->generic_count,
                          &dc->generic_start, &dc->generic_count, &ok);
            dc->field_start = cf_cur;
            dc->field_count = (uint32_t)sc->field_count;
            for (size_t j = 0; j < sc->field_count && ok; j++) {
                const RModFieldSpec *sf = &sc->fields[j];
                RModField *df = &cfields[cf_cur++];
                df->name_off    = strpool_intern(&sp, sf->name, &ok);
                df->type_off    = strpool_intern(&sp, sf->type, &ok);
                df->byte_offset = sf->byte_offset;
                df->size        = sf->size;
                df->align       = sf->align;
                df->is_let      = sf->is_let ? 1u : 0u;
            }
            dc->vtable_start = vt_cur;
            dc->vtable_count = (uint32_t)sc->vtable_count;
            for (size_t j = 0; j < sc->vtable_count && ok; j++) {
                uint32_t vti = vt_cur++;
                const RMod2VTableEntrySpec *sv = &sc->vtable[j];
                RMod2VTableEntry *dv = &vtable[vti];
                dv->slot_index      = sv->slot_index;
                dv->kind            = sv->kind;
                dv->name_off        = strpool_intern(&sp, sv->name, &ok);
                dv->signature_off   = strpool_intern(&sp, sv->signature, &ok);
                dv->return_type_off = strpool_intern(&sp, sv->return_type, &ok);
                dv->mangled_sym_off = strpool_intern(&sp, sv->mangled_sym, &ok);
                dv->flags           = sv->flags;
                emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_VTABLE, vti,
                              sv->generics, sv->generic_count,
                              &dv->generic_start, &dv->generic_count, &ok);
                emit_params(eparams, &ep_cur, &sp, sv->params, sv->param_count,
                            &dv->param_start, &dv->param_count, &ok);
            }
        }

        for (size_t i = 0; i < n_exts && ok; i++) {
            const RMod2ExtensionSpec *se = &sorted_exts[i];
            RMod2Extension *de = &exts[i];
            de->extended_type_off = strpool_intern(&sp, se->extended_type, &ok);
            de->conformances_off  = strpool_intern(&sp, se->conformances, &ok);
            de->where_clause_off  = strpool_intern(&sp, se->where_clause, &ok);
            de->flags             = se->flags;
            emit_generics(gparams, &g_cur, &sp, RMOD2_OWNER_EXTENSION, (uint32_t)i,
                          se->generics, se->generic_count,
                          &de->generic_start, &de->generic_count, &ok);
            emit_members(members, &m_cur, gparams, &g_cur, eparams, &ep_cur,
                         &sp, se->members, se->member_count,
                         &de->member_start, &de->member_count, &ok);
        }
    }

    if (!ok) goto cleanup;

    /* Only sections with a record size of 4 modulo 8 need padding. */
    size_t pad = 4u * (spec->import_count % 2u + spec->const_count % 2u);
    if (v2) {
        pad += 4u * (n_smeta % 2u + n_emeta % 2u + n_preqs % 2u + n_wts % 2u + n_members % 2u);
        pad += (8u - sp.len % 8u) % 8u;
    }
    if (pad > plan.remaining || sp.len > plan.remaining - pad) goto cleanup;

    /* Populate decl hash table AFTER strtab finishes reallocating. */
    for (size_t i = 0; i < spec->struct_count; i++)
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, structs[i].name_off, RMOD_DECL_STRUCT, (uint32_t)i);
    for (size_t i = 0; i < spec->enum_count; i++)
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, enums[i].name_off, RMOD_DECL_ENUM, (uint32_t)i);
    for (size_t i = 0; i < spec->func_count; i++)
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, funcs[i].name_off, RMOD_DECL_FUNC, (uint32_t)i);
    for (size_t i = 0; i < spec->const_count; i++) {
        uint32_t dkind = (consts[i].flags & RMOD_CONST_FLAG_TYPEALIAS)
            ? RMOD_DECL_TYPEALIAS : RMOD_DECL_CONST;
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, consts[i].name_off, dkind, (uint32_t)i);
    }
    for (size_t i = 0; i < n_protos; i++)
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, protos[i].name_off, RMOD_DECL_PROTOCOL, (uint32_t)i);
    for (size_t i = 0; i < n_classes; i++)
        decl_ht_insert(decl_ht, decl_ht_cap, sp.data, classes[i].name_off, RMOD_DECL_CLASS, (uint32_t)i);

    /* Compute 8-byte aligned offsets for RMOD1 sections. */
    uint32_t off = align_up((uint32_t)sizeof(RModHeader), 8u);
    hdr.nimports       = (uint32_t)spec->import_count;
    hdr.nstructs       = (uint32_t)spec->struct_count;
    hdr.nfields        = (uint32_t)total_fields;
    hdr.nenums         = (uint32_t)spec->enum_count;
    hdr.nenum_cases    = (uint32_t)total_cases;
    hdr.nfuncs         = (uint32_t)spec->func_count;
    hdr.nparams        = (uint32_t)total_params;
    hdr.nconsts        = (uint32_t)spec->const_count;
    hdr.decl_ht_cap    = decl_ht_cap;

    hdr.imports_off    = off; off = align_up(off + (uint32_t)(spec->import_count * sizeof(uint32_t)), 8u);
    hdr.structs_off    = off; off = align_up(off + (uint32_t)(spec->struct_count * sizeof(RModStruct)), 8u);
    hdr.fields_off     = off; off = align_up(off + (uint32_t)(total_fields * sizeof(RModField)), 8u);
    hdr.enums_off      = off; off = align_up(off + (uint32_t)(spec->enum_count * sizeof(RModEnum)), 8u);
    hdr.enum_cases_off = off; off = align_up(off + (uint32_t)(total_cases * sizeof(RModEnumCase)), 8u);
    hdr.funcs_off      = off; off = align_up(off + (uint32_t)(spec->func_count * sizeof(RModFunc)), 8u);
    hdr.params_off     = off; off = align_up(off + (uint32_t)(total_params * sizeof(RModParam)), 8u);
    hdr.consts_off     = off; off = align_up(off + (uint32_t)(spec->const_count * sizeof(RModConst)), 8u);
    hdr.decl_ht_off    = off; off = align_up(off + (uint32_t)(decl_ht_cap * sizeof(RModDeclRef)), 8u);
    hdr.strtab_off     = off;
    hdr.strtab_size    = sp.len;
    if (v2) off = align_up(off + sp.len, 8u);

    RMod2ExtHeader ext;
    memset(&ext, 0, sizeof(ext));
    uint32_t ext_hdr_off = 0;
    if (v2) {
        ext_hdr_off = off;
        hdr.reserved = ext_hdr_off;
        memcpy(ext.magic, RMOD2_EXT_MAGIC, 4);
        ext.version         = RMOD2_VERSION;
        ext.v2_content_hash = hdr.content_hash;
        ext.ngeneric_params = (uint32_t)n_generics;
        ext.nstruct_meta    = (uint32_t)n_smeta;
        ext.nenum_meta      = (uint32_t)n_emeta;
        ext.nfunc_meta      = (uint32_t)n_fmeta;
        ext.nprotocols      = (uint32_t)n_protos;
        ext.nproto_reqs     = (uint32_t)n_preqs;
        ext.nwitness_tables = (uint32_t)n_wts;
        ext.nclasses        = (uint32_t)n_classes;
        ext.nclass_fields   = (uint32_t)n_cfields;
        ext.nvtable_entries = (uint32_t)n_vtable;
        ext.nextensions     = (uint32_t)n_exts;
        ext.nmembers        = (uint32_t)n_members;
        ext.next_params     = (uint32_t)n_eparams;
        ext.nview_props     = (uint32_t)n_vprops;

        off = align_up(ext_hdr_off + (uint32_t)sizeof(RMod2ExtHeader), 8u);
        ext.generic_params_off = off; off = align_up(off + (uint32_t)(n_generics * sizeof(RMod2GenericParam)), 8u);
        ext.struct_meta_off    = off; off = align_up(off + (uint32_t)(n_smeta * sizeof(RMod2StructMeta)), 8u);
        ext.enum_meta_off      = off; off = align_up(off + (uint32_t)(n_emeta * sizeof(RMod2EnumMeta)), 8u);
        ext.func_meta_off      = off; off = align_up(off + (uint32_t)(n_fmeta * sizeof(RMod2FuncMeta)), 8u);
        ext.protocols_off      = off; off = align_up(off + (uint32_t)(n_protos * sizeof(RMod2Protocol)), 8u);
        ext.proto_reqs_off     = off; off = align_up(off + (uint32_t)(n_preqs * sizeof(RMod2ProtoReq)), 8u);
        ext.witness_tables_off = off; off = align_up(off + (uint32_t)(n_wts * sizeof(RMod2WitnessTable)), 8u);
        ext.classes_off        = off; off = align_up(off + (uint32_t)(n_classes * sizeof(RMod2Class)), 8u);
        ext.class_fields_off   = off; off = align_up(off + (uint32_t)(n_cfields * sizeof(RModField)), 8u);
        ext.vtable_entries_off = off; off = align_up(off + (uint32_t)(n_vtable * sizeof(RMod2VTableEntry)), 8u);
        ext.extensions_off     = off; off = align_up(off + (uint32_t)(n_exts * sizeof(RMod2Extension)), 8u);
        ext.members_off        = off; off = align_up(off + (uint32_t)(n_members * sizeof(RMod2Member)), 8u);
        ext.ext_params_off     = off; off = align_up(off + (uint32_t)(n_eparams * sizeof(RModParam)), 8u);
        ext.view_props_off     = off;
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) goto cleanup;

    uint32_t cur = 0;
    bool wok = (fwrite(&hdr, 1, sizeof(hdr), fp) == sizeof(hdr));
    cur = (uint32_t)sizeof(hdr);

#define EMIT_SEC(target_off, ptr, count, elem_sz) do { \
    if (wok && (target_off) > cur) { wok = write_zeros(fp, (target_off) - cur); cur = (target_off); } \
    if (wok && (count) > 0) { \
        size_t bytes = (size_t)(count) * (elem_sz); \
        wok = (fwrite((ptr), 1, bytes, fp) == bytes); \
        cur += (uint32_t)bytes; \
    } \
} while (0)

    EMIT_SEC(hdr.imports_off, imports, hdr.nimports, sizeof(uint32_t));
    EMIT_SEC(hdr.structs_off, structs, hdr.nstructs, sizeof(RModStruct));
    EMIT_SEC(hdr.fields_off, fields, hdr.nfields, sizeof(RModField));
    EMIT_SEC(hdr.enums_off, enums, hdr.nenums, sizeof(RModEnum));
    EMIT_SEC(hdr.enum_cases_off, cases, hdr.nenum_cases, sizeof(RModEnumCase));
    EMIT_SEC(hdr.funcs_off, funcs, hdr.nfuncs, sizeof(RModFunc));
    EMIT_SEC(hdr.params_off, params, hdr.nparams, sizeof(RModParam));
    EMIT_SEC(hdr.consts_off, consts, hdr.nconsts, sizeof(RModConst));
    EMIT_SEC(hdr.decl_ht_off, decl_ht, hdr.decl_ht_cap, sizeof(RModDeclRef));
    EMIT_SEC(hdr.strtab_off, sp.data, hdr.strtab_size, 1u);

    if (v2) {
        EMIT_SEC(ext_hdr_off, &ext, 1u, sizeof(ext));
        EMIT_SEC(ext.generic_params_off, gparams, ext.ngeneric_params, sizeof(RMod2GenericParam));
        EMIT_SEC(ext.struct_meta_off, smeta, ext.nstruct_meta, sizeof(RMod2StructMeta));
        EMIT_SEC(ext.enum_meta_off, emeta, ext.nenum_meta, sizeof(RMod2EnumMeta));
        EMIT_SEC(ext.func_meta_off, fmeta, ext.nfunc_meta, sizeof(RMod2FuncMeta));
        EMIT_SEC(ext.protocols_off, protos, ext.nprotocols, sizeof(RMod2Protocol));
        EMIT_SEC(ext.proto_reqs_off, preqs, ext.nproto_reqs, sizeof(RMod2ProtoReq));
        EMIT_SEC(ext.witness_tables_off, wts, ext.nwitness_tables, sizeof(RMod2WitnessTable));
        EMIT_SEC(ext.classes_off, classes, ext.nclasses, sizeof(RMod2Class));
        EMIT_SEC(ext.class_fields_off, cfields, ext.nclass_fields, sizeof(RModField));
        EMIT_SEC(ext.vtable_entries_off, vtable, ext.nvtable_entries, sizeof(RMod2VTableEntry));
        EMIT_SEC(ext.extensions_off, exts, ext.nextensions, sizeof(RMod2Extension));
        EMIT_SEC(ext.members_off, members, ext.nmembers, sizeof(RMod2Member));
        EMIT_SEC(ext.ext_params_off, eparams, ext.next_params, sizeof(RModParam));
        EMIT_SEC(ext.view_props_off, vprops, ext.nview_props, sizeof(RMod2ViewProp));
    }

#undef EMIT_SEC

    if (fclose(fp) != 0) wok = false;
    if (wok) rc = 0;

cleanup:
    free(imports);
    free(structs);
    free(fields);
    free(enums);
    free(cases);
    free(funcs);
    free(params);
    free(consts);
    free(decl_ht);
    free(sorted_exts);
    free(gparams);
    free(smeta);
    free(emeta);
    free(fmeta);
    free(protos);
    free(preqs);
    free(wts);
    free(classes);
    free(cfields);
    free(vtable);
    free(exts);
    free(members);
    free(eparams);
    free(vprops);
    strpool_free(&sp);
    return rc;
}

int rmod_write(const char *path, const RModSpec *spec) {
    return rmod_write_internal(path, spec, NULL);
}

int rmod2_write(const char *path, const RMod2Spec *spec) {
    if (!spec) return -1;
    return rmod_write_internal(path, &spec->base, spec);
}

/* ---------- Wave-23F In-Memory O(1) Indices (built in rmod_open, freed in rmod_close) ---------- */

typedef struct RModHtSlotU32 {
    uint32_t value;    /* RMOD_EMPTY_SLOT when empty */
    uint32_t hash_hi;
} RModHtSlotU32;

typedef struct RModHtSlotRange {
    uint32_t start;    /* RMOD_EMPTY_SLOT when empty */
    uint32_t count;
    uint32_t hash_hi;
} RModHtSlotRange;

typedef struct RModMemberNode {
    uint32_t owner_kind;  /* RMOD2_OWNER_STRUCT / ENUM / EXTENSION */
    uint32_t owner_idx;
    uint32_t member_idx;  /* index into m->members[] */
    uint32_t next;        /* next node index or RMOD_EMPTY_SLOT */
} RModMemberNode;

typedef struct RModIndex {
    /* O(1) extension range lookup: extended_type -> [start, start+count) in m->extensions[] */
    RModHtSlotRange *ext_ht;
    uint32_t         ext_ht_cap;

    /* O(1) witness table lookup: (conforming_type, protocol_name) -> wt_idx */
    RModHtSlotU32   *wt_ht;
    uint32_t         wt_ht_cap;

    /* O(1) protocol requirement lookup: (proto_idx, req_name) -> head in proto_req_next[] */
    RModHtSlotU32   *preq_ht;
    uint32_t         preq_ht_cap;
    uint32_t        *preq_next;
    uint32_t        *preq_owner;   /* proto_idx per req */

    /* O(1) class vtable lookup: (class_idx, name) -> head in vt_next[] */
    RModHtSlotU32   *vt_ht;
    uint32_t         vt_ht_cap;
    uint32_t        *vt_next;
    uint32_t        *vt_owner;     /* class_idx per vtable entry */

    /* O(1) type & extension member lookup: (type_name, member_name) -> head in mem_nodes[] */
    RModHtSlotU32   *mem_ht;
    uint32_t         mem_ht_cap;
    RModMemberNode  *mem_nodes;
    uint32_t         mem_node_count;
} RModIndex;

static uint64_t hash_pair_str(const char *a, const char *b) {
    uint64_t h = fnv1a_init();
    if (!a) a = "";
    if (!b) b = "";
    h = fnv1a_bytes(h, a, strlen(a));
    uint8_t sep = 0;
    h = fnv1a_bytes(h, &sep, 1);
    h = fnv1a_bytes(h, b, strlen(b));
    return h;
}

static uint64_t hash_idx_str(uint32_t idx, const char *s) {
    uint64_t h = fnv1a_init();
    h = fnv1a_bytes(h, &idx, sizeof(idx));
    uint8_t sep = 0;
    h = fnv1a_bytes(h, &sep, 1);
    if (!s) s = "";
    h = fnv1a_bytes(h, s, strlen(s));
    return h;
}

static bool rmod_token_list_contains(const char *csv, const char *needle, bool strip_swift_prefix) {
    if (!csv || !csv[0] || !needle || !needle[0]) return false;
    const char *n = needle;
    if (strip_swift_prefix && strncmp(n, "Swift.", 6) == 0 && n[6] != '\0') n += 6;
    size_t nlen = strlen(n);

    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        const char *tok = start;
        size_t tlen = (size_t)(end - start);
        if (strip_swift_prefix && tlen > 6 && memcmp(tok, "Swift.", 6) == 0) {
            tok += 6;
            tlen -= 6;
        }
        if (tlen == nlen && memcmp(tok, n, nlen) == 0) return true;
        if (*p == ',') p++;
    }
    return false;
}

static void rmod_index_free(RModIndex *ix) {
    if (!ix) return;
    free(ix->ext_ht);
    free(ix->wt_ht);
    free(ix->preq_ht);
    free(ix->preq_next);
    free(ix->preq_owner);
    free(ix->vt_ht);
    free(ix->vt_next);
    free(ix->vt_owner);
    free(ix->mem_ht);
    free(ix->mem_nodes);
    free(ix);
}

static void rmod_mem_ht_insert(RModIndex *ix, const char *owner_name, const char *member_name,
                               uint32_t owner_kind, uint32_t owner_idx, uint32_t member_idx,
                               uint32_t max_nodes) {
    if (!ix->mem_ht || ix->mem_node_count >= max_nodes) return;
    uint32_t nid = ix->mem_node_count++;
    uint64_t h = hash_pair_str(owner_name, member_name);
    uint32_t mask = ix->mem_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t slot = (uint32_t)h & mask;

    /* Find existing head for exact (owner_name, member_name) or empty slot. */
    uint32_t head = RMOD_EMPTY_SLOT;
    uint32_t target_slot = slot;
    for (;;) {
        RModHtSlotU32 *s = &ix->mem_ht[slot];
        if (s->value == RMOD_EMPTY_SLOT) {
            target_slot = slot;
            break;
        }
        if (s->hash_hi == hi) {
            head = s->value;
            target_slot = slot;
            break;
        }
        slot = (slot + 1u) & mask;
    }

    ix->mem_nodes[nid].owner_kind = owner_kind;
    ix->mem_nodes[nid].owner_idx  = owner_idx;
    ix->mem_nodes[nid].member_idx = member_idx;
    ix->mem_nodes[nid].next       = head;
    ix->mem_ht[target_slot].value   = nid;
    ix->mem_ht[target_slot].hash_hi = hi;
}

static RModIndex *rmod_index_build(const RMod *m) {
    if (!rmod_has_v2(m)) return NULL;
    const RMod2ExtHeader *v2 = m->v2_hdr;
    if (v2->nextensions == 0 && v2->nwitness_tables == 0 &&
        v2->nproto_reqs == 0 && v2->nvtable_entries == 0 &&
        v2->nmembers == 0) {
        return NULL;
    }

    RModIndex *ix = (RModIndex *)calloc(1, sizeof(*ix));
    if (!ix) return NULL;

    /* 1. Extension range table (m->extensions[] is sorted by extended_type). */
    if (v2->nextensions > 0) {
        ix->ext_ht_cap = next_pow2(v2->nextensions);
        ix->ext_ht = (RModHtSlotRange *)malloc(ix->ext_ht_cap * sizeof(*ix->ext_ht));
        if (!ix->ext_ht) { rmod_index_free(ix); return NULL; }
        for (uint32_t i = 0; i < ix->ext_ht_cap; i++) {
            ix->ext_ht[i].start = RMOD_EMPTY_SLOT;
            ix->ext_ht[i].count = 0;
            ix->ext_ht[i].hash_hi = 0;
        }
        uint32_t mask = ix->ext_ht_cap - 1u;
        uint32_t i = 0;
        while (i < v2->nextensions) {
            const char *tname = rmod_str(m, m->extensions[i].extended_type_off);
            uint32_t j = i + 1u;
            while (j < v2->nextensions &&
                   strcmp(rmod_str(m, m->extensions[j].extended_type_off), tname) == 0) {
                j++;
            }
            uint64_t h = hash_name_key(tname);
            uint32_t slot = (uint32_t)h & mask;
            while (ix->ext_ht[slot].start != RMOD_EMPTY_SLOT) slot = (slot + 1u) & mask;
            ix->ext_ht[slot].start   = i;
            ix->ext_ht[slot].count   = j - i;
            ix->ext_ht[slot].hash_hi = (uint32_t)(h >> 32);
            i = j;
        }
    }

    /* 2. Witness table lookup: (conforming_type, protocol_name) -> wt_idx. */
    if (v2->nwitness_tables > 0) {
        ix->wt_ht_cap = next_pow2(v2->nwitness_tables);
        ix->wt_ht = (RModHtSlotU32 *)malloc(ix->wt_ht_cap * sizeof(*ix->wt_ht));
        if (!ix->wt_ht) { rmod_index_free(ix); return NULL; }
        for (uint32_t i = 0; i < ix->wt_ht_cap; i++) {
            ix->wt_ht[i].value = RMOD_EMPTY_SLOT;
            ix->wt_ht[i].hash_hi = 0;
        }
        uint32_t mask = ix->wt_ht_cap - 1u;
        for (uint32_t i = 0; i < v2->nwitness_tables; i++) {
            const RMod2WitnessTable *wt = &m->witness_tables[i];
            uint64_t h = hash_pair_str(rmod_str(m, wt->conforming_type_off),
                                       rmod_str(m, wt->protocol_name_off));
            uint32_t slot = (uint32_t)h & mask;
            while (ix->wt_ht[slot].value != RMOD_EMPTY_SLOT) slot = (slot + 1u) & mask;
            ix->wt_ht[slot].value   = i;
            ix->wt_ht[slot].hash_hi = (uint32_t)(h >> 32);
        }
    }

    /* 3. Protocol requirement lookup: (proto_idx, req_name) -> list of req_idx. */
    if (v2->nproto_reqs > 0 && v2->nprotocols > 0) {
        ix->preq_ht_cap = next_pow2(v2->nproto_reqs);
        ix->preq_ht = (RModHtSlotU32 *)malloc(ix->preq_ht_cap * sizeof(*ix->preq_ht));
        ix->preq_next = (uint32_t *)malloc(v2->nproto_reqs * sizeof(uint32_t));
        ix->preq_owner = (uint32_t *)malloc(v2->nproto_reqs * sizeof(uint32_t));
        if (!ix->preq_ht || !ix->preq_next || !ix->preq_owner) {
            rmod_index_free(ix);
            return NULL;
        }
        for (uint32_t i = 0; i < ix->preq_ht_cap; i++) {
            ix->preq_ht[i].value = RMOD_EMPTY_SLOT;
            ix->preq_ht[i].hash_hi = 0;
        }
        for (uint32_t i = 0; i < v2->nproto_reqs; i++) {
            ix->preq_next[i] = RMOD_EMPTY_SLOT;
            ix->preq_owner[i] = RMOD_EMPTY_SLOT;
        }
        uint32_t mask = ix->preq_ht_cap - 1u;
        for (uint32_t pi = 0; pi < v2->nprotocols; pi++) {
            const RMod2Protocol *p = &m->protocols[pi];
            if (p->req_start > v2->nproto_reqs || p->req_count > v2->nproto_reqs - p->req_start)
                continue;
            /* Walk backwards so the head keeps declaration order. */
            for (uint32_t k = p->req_count; k > 0; k--) {
                uint32_t ri = p->req_start + (k - 1u);
                /* A shared slice needs the linear fallback. The index stores
                 * just one owner per requirement or vtable entry. */
                if (ix->preq_owner[ri] != RMOD_EMPTY_SLOT) { rmod_index_free(ix); return NULL; }
                const char *rname = rmod_str(m, m->proto_reqs[ri].name_off);
                uint64_t h = hash_idx_str(pi, rname);
                uint32_t hi = (uint32_t)(h >> 32);
                uint32_t slot = (uint32_t)h & mask;
                for (;;) {
                    RModHtSlotU32 *s = &ix->preq_ht[slot];
                    if (s->value == RMOD_EMPTY_SLOT) {
                        ix->preq_owner[ri] = pi;
                        ix->preq_next[ri] = RMOD_EMPTY_SLOT;
                        s->value = ri;
                        s->hash_hi = hi;
                        break;
                    }
                    if (s->hash_hi == hi && ix->preq_owner[s->value] == pi &&
                        strcmp(rmod_str(m, m->proto_reqs[s->value].name_off), rname) == 0) {
                        ix->preq_owner[ri] = pi;
                        ix->preq_next[ri] = s->value;
                        s->value = ri;
                        break;
                    }
                    slot = (slot + 1u) & mask;
                }
            }
        }
    }

    /* 4. Class vtable lookup: (class_idx, name) -> list of vt_idx. */
    if (v2->nvtable_entries > 0 && v2->nclasses > 0) {
        ix->vt_ht_cap = next_pow2(v2->nvtable_entries);
        ix->vt_ht = (RModHtSlotU32 *)malloc(ix->vt_ht_cap * sizeof(*ix->vt_ht));
        ix->vt_next = (uint32_t *)malloc(v2->nvtable_entries * sizeof(uint32_t));
        ix->vt_owner = (uint32_t *)malloc(v2->nvtable_entries * sizeof(uint32_t));
        if (!ix->vt_ht || !ix->vt_next || !ix->vt_owner) {
            rmod_index_free(ix);
            return NULL;
        }
        for (uint32_t i = 0; i < ix->vt_ht_cap; i++) {
            ix->vt_ht[i].value = RMOD_EMPTY_SLOT;
            ix->vt_ht[i].hash_hi = 0;
        }
        for (uint32_t i = 0; i < v2->nvtable_entries; i++) {
            ix->vt_next[i] = RMOD_EMPTY_SLOT;
            ix->vt_owner[i] = RMOD_EMPTY_SLOT;
        }
        uint32_t mask = ix->vt_ht_cap - 1u;
        for (uint32_t ci = 0; ci < v2->nclasses; ci++) {
            const RMod2Class *c = &m->classes[ci];
            if (c->vtable_start > v2->nvtable_entries ||
                c->vtable_count > v2->nvtable_entries - c->vtable_start)
                continue;
            for (uint32_t k = c->vtable_count; k > 0; k--) {
                uint32_t vi = c->vtable_start + (k - 1u);
                if (ix->vt_owner[vi] != RMOD_EMPTY_SLOT) { rmod_index_free(ix); return NULL; }
                const char *vname = rmod_str(m, m->vtable_entries[vi].name_off);
                uint64_t h = hash_idx_str(ci, vname);
                uint32_t hi = (uint32_t)(h >> 32);
                uint32_t slot = (uint32_t)h & mask;
                for (;;) {
                    RModHtSlotU32 *s = &ix->vt_ht[slot];
                    if (s->value == RMOD_EMPTY_SLOT) {
                        ix->vt_owner[vi] = ci;
                        ix->vt_next[vi] = RMOD_EMPTY_SLOT;
                        s->value = vi;
                        s->hash_hi = hi;
                        break;
                    }
                    if (s->hash_hi == hi && ix->vt_owner[s->value] == ci &&
                        strcmp(rmod_str(m, m->vtable_entries[s->value].name_off), vname) == 0) {
                        ix->vt_owner[vi] = ci;
                        ix->vt_next[vi] = s->value;
                        s->value = vi;
                        break;
                    }
                    slot = (slot + 1u) & mask;
                }
            }
        }
    }

    /* 5. Type & extension member lookup: (type_name, member_name) -> list of nodes. */
    if (v2->nmembers > 0) {
        ix->mem_ht_cap = next_pow2(v2->nmembers);
        ix->mem_ht = (RModHtSlotU32 *)malloc(ix->mem_ht_cap * sizeof(*ix->mem_ht));
        ix->mem_nodes = (RModMemberNode *)malloc(v2->nmembers * sizeof(*ix->mem_nodes));
        if (!ix->mem_ht || !ix->mem_nodes) {
            rmod_index_free(ix);
            return NULL;
        }
        for (uint32_t i = 0; i < ix->mem_ht_cap; i++) {
            ix->mem_ht[i].value = RMOD_EMPTY_SLOT;
            ix->mem_ht[i].hash_hi = 0;
        }
        /* Insert in reverse precedence (extensions -> enum_meta -> struct_meta) so head
         * traversal visits struct_meta first, then enum_meta, then extensions in order. */
        for (uint32_t ei = v2->nextensions; ei > 0; ei--) {
            uint32_t idx_e = ei - 1u;
            const RMod2Extension *ext = &m->extensions[idx_e];
            if (ext->member_start > v2->nmembers || ext->member_count > v2->nmembers - ext->member_start)
                continue;
            const char *tname = rmod_str(m, ext->extended_type_off);
            for (uint32_t k = ext->member_count; k > 0; k--) {
                uint32_t mi = ext->member_start + (k - 1u);
                rmod_mem_ht_insert(ix, tname, rmod_str(m, m->members[mi].name_off),
                                   RMOD2_OWNER_EXTENSION, idx_e, mi, v2->nmembers);
            }
        }
        if (m->enum_meta) {
            for (uint32_t ei = v2->nenum_meta; ei > 0; ei--) {
                uint32_t idx_e = ei - 1u;
                const RMod2EnumMeta *em = &m->enum_meta[idx_e];
                if (em->member_start > v2->nmembers || em->member_count > v2->nmembers - em->member_start)
                    continue;
                const char *tname = rmod_str(m, m->enums[idx_e].name_off);
                for (uint32_t k = em->member_count; k > 0; k--) {
                    uint32_t mi = em->member_start + (k - 1u);
                    rmod_mem_ht_insert(ix, tname, rmod_str(m, m->members[mi].name_off),
                                       RMOD2_OWNER_ENUM, idx_e, mi, v2->nmembers);
                }
            }
        }
        if (m->struct_meta) {
            for (uint32_t si = v2->nstruct_meta; si > 0; si--) {
                uint32_t idx_s = si - 1u;
                const RMod2StructMeta *sm = &m->struct_meta[idx_s];
                if (sm->member_start > v2->nmembers || sm->member_count > v2->nmembers - sm->member_start)
                    continue;
                const char *tname = rmod_str(m, m->structs[idx_s].name_off);
                for (uint32_t k = sm->member_count; k > 0; k--) {
                    uint32_t mi = sm->member_start + (k - 1u);
                    rmod_mem_ht_insert(ix, tname, rmod_str(m, m->members[mi].name_off),
                                       RMOD2_OWNER_STRUCT, idx_s, mi, v2->nmembers);
                }
            }
        }
    }

    return ix;
}

static const char *rmod_mem_node_owner_name(const RMod *m, const RModMemberNode *nd) {
    if (nd->owner_kind == RMOD2_OWNER_STRUCT && nd->owner_idx < m->hdr->nstructs)
        return rmod_str(m, m->structs[nd->owner_idx].name_off);
    if (nd->owner_kind == RMOD2_OWNER_ENUM && nd->owner_idx < m->hdr->nenums)
        return rmod_str(m, m->enums[nd->owner_idx].name_off);
    if (nd->owner_kind == RMOD2_OWNER_EXTENSION && nd->owner_idx < m->v2_hdr->nextensions)
        return rmod_str(m, m->extensions[nd->owner_idx].extended_type_off);
    return "";
}

static uint32_t rmod_mem_ht_head(const RMod *m, const char *type_name, const char *member_name) {
    if (!m || !m->idx || !m->idx->mem_ht || !type_name || !member_name) return RMOD_EMPTY_SLOT;
    uint64_t h = hash_pair_str(type_name, member_name);
    uint32_t mask = m->idx->mem_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t slot = (uint32_t)h & mask;
    for (;;) {
        const RModHtSlotU32 *s = &m->idx->mem_ht[slot];
        if (s->value == RMOD_EMPTY_SLOT) return RMOD_EMPTY_SLOT;
        if (s->hash_hi == hi) return s->value;
        slot = (slot + 1u) & mask;
    }
}

/* ---------- Reader ---------- */

const char *rmod_str(const RMod *m, uint32_t off) {
    if (!m || !m->strtab || off >= m->strtab_size) return "";
    return m->strtab + off;
}

bool rmod_has_v2(const RMod *m) {
    return m && m->has_v2 && m->v2_hdr != NULL;
}

/* Imported modules expose their mapped arrays directly. Validate nested
 * ranges and string references before publishing those pointers. */
static bool record_slice(uint32_t start, uint32_t count, uint32_t total) {
    return start <= total && count <= total - start;
}

static bool valid_params(const RModParam *params, uint32_t count, uint32_t n) {
    for (uint32_t i = 0; i < count; ++i) {
        const RModParam *p = &params[i];
        if (p->label_off >= n || p->name_off >= n || p->type_off >= n) return false;
    }
    return true;
}

static bool valid_fields(const RModField *fields, uint32_t count, uint32_t n) {
    for (uint32_t i = 0; i < count; ++i) {
        if (fields[i].name_off >= n || fields[i].type_off >= n) return false;
    }
    return true;
}

static bool valid_base_records(const RMod *m) {
    const RModHeader *h = m->hdr;
    const uint32_t n = h->strtab_size;
    if (h->mod_name_off >= n || h->platform_off >= n || h->minos_off >= n ||
        !valid_params(m->params, h->nparams, n) || !valid_fields(m->fields, h->nfields, n))
        return false;
    for (uint32_t i = 0; i < h->nimports; ++i)
        if (m->imports[i] >= n) return false;
    for (uint32_t i = 0; i < h->nstructs; ++i) {
        const RModStruct *s = &m->structs[i];
        if (s->name_off >= n || s->vwt_sym_off >= n || s->nominal_sym_off >= n ||
            s->metadata_sym_off >= n || s->conformances_off >= n ||
            !record_slice(s->field_start, s->field_count, h->nfields)) return false;
    }
    for (uint32_t i = 0; i < h->nenums; ++i) {
        const RModEnum *e = &m->enums[i];
        if (e->name_off >= n || e->raw_type_off >= n || e->vwt_sym_off >= n ||
            e->nominal_sym_off >= n || e->metadata_sym_off >= n || e->conformances_off >= n ||
            !record_slice(e->case_start, e->case_count, h->nenum_cases)) return false;
    }
    for (uint32_t i = 0; i < h->nenum_cases; ++i) {
        const RModEnumCase *c = &m->enum_cases[i];
        if (c->name_off >= n || c->payload_type_off >= n || c->raw_value_off >= n) return false;
    }
    for (uint32_t i = 0; i < h->nfuncs; ++i) {
        const RModFunc *f = &m->funcs[i];
        if (f->name_off >= n || f->return_type_off >= n || f->mangled_sym_off >= n ||
            !record_slice(f->param_start, f->param_count, h->nparams)) return false;
    }
    for (uint32_t i = 0; i < h->nconsts; ++i) {
        const RModConst *c = &m->consts[i];
        if (c->name_off >= n || c->type_off >= n || c->value_off >= n || c->mangled_sym_off >= n)
            return false;
    }
    return true;
}

static bool valid_decl_refs(const RMod *m) {
    const RModHeader *h = m->hdr;
    const RMod2ExtHeader *v = m->v2_hdr;
    const uint32_t limits[] = {
        [RMOD_DECL_STRUCT] = h->nstructs,
        [RMOD_DECL_ENUM] = h->nenums,
        [RMOD_DECL_FUNC] = h->nfuncs,
        [RMOD_DECL_CONST] = h->nconsts,
        [RMOD_DECL_PROTOCOL] = v ? v->nprotocols : 0,
        [RMOD_DECL_CLASS] = v ? v->nclasses : 0,
        [RMOD_DECL_EXTENSION] = v ? v->nextensions : 0,
        [RMOD_DECL_TYPEALIAS] = h->nconsts
    };
    for (uint32_t i = 0; i < h->decl_ht_cap; ++i) {
        const RModDeclRef *r = &m->decl_ht[i];
        if (r->name_off == RMOD_EMPTY_SLOT) continue;
        if (r->name_off >= h->strtab_size || r->kind >= sizeof(limits) / sizeof(*limits) ||
            r->index >= limits[r->kind]) return false;
    }
    return true;
}

static bool valid_extension_records(const RMod *m) {
    const RMod2ExtHeader *v = m->v2_hdr;
    const uint32_t n = m->strtab_size;
    if (!valid_params(m->ext_params, v->next_params, n) ||
        !valid_fields(m->class_fields, v->nclass_fields, n)) return false;
    for (uint32_t i = 0; i < v->ngeneric_params; ++i) {
        const RMod2GenericParam *p = &m->generic_params[i];
        if (p->name_off >= n || p->constraints_off >= n) return false;
    }
    for (uint32_t i = 0; i < v->nstruct_meta; ++i) {
        const RMod2StructMeta *s = &m->struct_meta[i];
        if (s->where_clause_off >= n ||
            !record_slice(s->generic_start, s->generic_count, v->ngeneric_params) ||
            !record_slice(s->member_start, s->member_count, v->nmembers) ||
            !record_slice(s->view_prop_start, s->view_prop_count, v->nview_props)) return false;
    }
    for (uint32_t i = 0; i < v->nenum_meta; ++i) {
        const RMod2EnumMeta *e = &m->enum_meta[i];
        if (e->where_clause_off >= n ||
            !record_slice(e->generic_start, e->generic_count, v->ngeneric_params) ||
            !record_slice(e->member_start, e->member_count, v->nmembers)) return false;
    }
    for (uint32_t i = 0; i < v->nfunc_meta; ++i) {
        const RMod2FuncMeta *f = &m->func_meta[i];
        if (f->where_clause_off >= n || f->throws_type_off >= n ||
            !record_slice(f->generic_start, f->generic_count, v->ngeneric_params)) return false;
    }
    for (uint32_t i = 0; i < v->nprotocols; ++i) {
        const RMod2Protocol *p = &m->protocols[i];
        if (p->name_off >= n || p->inherited_off >= n || p->associated_types_off >= n ||
            p->descriptor_sym_off >= n || p->where_clause_off >= n ||
            !record_slice(p->generic_start, p->generic_count, v->ngeneric_params) ||
            !record_slice(p->wt_start, p->wt_count, v->nwitness_tables) ||
            !record_slice(p->req_start, p->req_count, v->nproto_reqs)) return false;
    }
    for (uint32_t i = 0; i < v->nproto_reqs; ++i) {
        const RMod2ProtoReq *r = &m->proto_reqs[i];
        if (r->name_off >= n || r->signature_off >= n || r->return_type_off >= n ||
            r->req_sym_off >= n || r->where_clause_off >= n ||
            !record_slice(r->generic_start, r->generic_count, v->ngeneric_params) ||
            !record_slice(r->param_start, r->param_count, v->next_params)) return false;
    }
    for (uint32_t i = 0; i < v->nwitness_tables; ++i) {
        const RMod2WitnessTable *w = &m->witness_tables[i];
        if (w->conforming_type_off >= n || w->protocol_name_off >= n ||
            w->symbol_off >= n || w->where_clause_off >= n) return false;
    }
    for (uint32_t i = 0; i < v->nclasses; ++i) {
        const RMod2Class *c = &m->classes[i];
        if (c->name_off >= n || c->superclass_off >= n || c->conformances_off >= n ||
            c->nominal_sym_off >= n || c->metadata_sym_off >= n || c->where_clause_off >= n ||
            !record_slice(c->generic_start, c->generic_count, v->ngeneric_params) ||
            !record_slice(c->field_start, c->field_count, v->nclass_fields) ||
            !record_slice(c->vtable_start, c->vtable_count, v->nvtable_entries)) return false;
    }
    for (uint32_t i = 0; i < v->nvtable_entries; ++i) {
        const RMod2VTableEntry *e = &m->vtable_entries[i];
        if (e->name_off >= n || e->signature_off >= n || e->return_type_off >= n ||
            e->mangled_sym_off >= n ||
            !record_slice(e->generic_start, e->generic_count, v->ngeneric_params) ||
            !record_slice(e->param_start, e->param_count, v->next_params)) return false;
    }
    for (uint32_t i = 0; i < v->nextensions; ++i) {
        const RMod2Extension *e = &m->extensions[i];
        if (e->extended_type_off >= n || e->conformances_off >= n || e->where_clause_off >= n ||
            !record_slice(e->generic_start, e->generic_count, v->ngeneric_params) ||
            !record_slice(e->member_start, e->member_count, v->nmembers)) return false;
    }
    for (uint32_t i = 0; i < v->nmembers; ++i) {
        const RMod2Member *r = &m->members[i];
        if (r->name_off >= n || r->type_or_ret_off >= n || r->signature_off >= n ||
            r->mangled_sym_off >= n || r->setter_sym_off >= n || r->value_off >= n ||
            r->where_clause_off >= n ||
            !record_slice(r->generic_start, r->generic_count, v->ngeneric_params) ||
            !record_slice(r->param_start, r->param_count, v->next_params)) return false;
    }
    for (uint32_t i = 0; i < v->nview_props; ++i) {
        const RMod2ViewProp *p = &m->view_props[i];
        if (p->name_off >= n || p->type_off >= n || p->wrapper_name_off >= n) return false;
    }
    return true;
}

RMod *rmod_open(const char *path) {
    if (!path) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(RModHeader)) {
        close(fd);
        return NULL;
    }

    size_t size = (size_t)st.st_size;
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return NULL;
    }

    const uint8_t *base = (const uint8_t *)map;
    const RModHeader *hdr = (const RModHeader *)base;
    bool is_v1 = (memcmp(hdr->magic, RMOD_MAGIC, 5) == 0 && hdr->version == RMOD_VERSION);
    bool is_v2 = (memcmp(hdr->magic, RMOD2_MAGIC, 5) == 0 && hdr->version == RMOD2_VERSION);
    if (!is_v1 && !is_v2) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    bool ok = true;
    ok = ok && is_pow2(hdr->decl_ht_cap);
    ok = ok && span_ok(size, hdr->imports_off, hdr->nimports, sizeof(uint32_t));
    ok = ok && span_ok(size, hdr->structs_off, hdr->nstructs, sizeof(RModStruct));
    ok = ok && span_ok(size, hdr->fields_off, hdr->nfields, sizeof(RModField));
    ok = ok && span_ok(size, hdr->enums_off, hdr->nenums, sizeof(RModEnum));
    ok = ok && span_ok(size, hdr->enum_cases_off, hdr->nenum_cases, sizeof(RModEnumCase));
    ok = ok && span_ok(size, hdr->funcs_off, hdr->nfuncs, sizeof(RModFunc));
    ok = ok && span_ok(size, hdr->params_off, hdr->nparams, sizeof(RModParam));
    ok = ok && span_ok(size, hdr->consts_off, hdr->nconsts, sizeof(RModConst));
    ok = ok && span_ok(size, hdr->decl_ht_off, hdr->decl_ht_cap, sizeof(RModDeclRef));
    ok = ok && span_ok(size, hdr->strtab_off, hdr->strtab_size, 1u);
    ok = ok && hdr->strtab_size > 0;
    if (ok && base[(size_t)hdr->strtab_off + hdr->strtab_size - 1u] != '\0') ok = false;

    const RMod2ExtHeader *v2_hdr = NULL;
    bool has_v2 = false;
    if (ok && (is_v2 || hdr->reserved != 0)) {
        uint32_t ext_off = hdr->reserved;
        if (ext_off % _Alignof(RMod2ExtHeader) != 0 ||
            !span_ok(size, ext_off, 1u, sizeof(RMod2ExtHeader))) {
            ok = false;
        } else {
            v2_hdr = (const RMod2ExtHeader *)(base + ext_off);
            if (memcmp(v2_hdr->magic, RMOD2_EXT_MAGIC, 4) != 0 ||
                v2_hdr->version != RMOD2_VERSION ||
                (is_v2 && v2_hdr->v2_content_hash != hdr->content_hash)) {
                ok = false;
            } else {
                ok = ok && span_ok(size, v2_hdr->generic_params_off, v2_hdr->ngeneric_params, sizeof(RMod2GenericParam));
                ok = ok && span_ok(size, v2_hdr->struct_meta_off,    v2_hdr->nstruct_meta,    sizeof(RMod2StructMeta));
                ok = ok && span_ok(size, v2_hdr->enum_meta_off,      v2_hdr->nenum_meta,      sizeof(RMod2EnumMeta));
                ok = ok && span_ok(size, v2_hdr->func_meta_off,      v2_hdr->nfunc_meta,      sizeof(RMod2FuncMeta));
                ok = ok && span_ok(size, v2_hdr->protocols_off,      v2_hdr->nprotocols,      sizeof(RMod2Protocol));
                ok = ok && span_ok(size, v2_hdr->proto_reqs_off,     v2_hdr->nproto_reqs,     sizeof(RMod2ProtoReq));
                ok = ok && span_ok(size, v2_hdr->witness_tables_off, v2_hdr->nwitness_tables, sizeof(RMod2WitnessTable));
                ok = ok && span_ok(size, v2_hdr->classes_off,        v2_hdr->nclasses,        sizeof(RMod2Class));
                ok = ok && span_ok(size, v2_hdr->class_fields_off,   v2_hdr->nclass_fields,   sizeof(RModField));
                ok = ok && span_ok(size, v2_hdr->vtable_entries_off, v2_hdr->nvtable_entries, sizeof(RMod2VTableEntry));
                ok = ok && span_ok(size, v2_hdr->extensions_off,     v2_hdr->nextensions,     sizeof(RMod2Extension));
                ok = ok && span_ok(size, v2_hdr->members_off,        v2_hdr->nmembers,        sizeof(RMod2Member));
                ok = ok && span_ok(size, v2_hdr->ext_params_off,     v2_hdr->next_params,     sizeof(RModParam));
                ok = ok && span_ok(size, v2_hdr->view_props_off,     v2_hdr->nview_props,     sizeof(RMod2ViewProp));
                ok = ok && (v2_hdr->nstruct_meta == 0 || v2_hdr->nstruct_meta == hdr->nstructs);
                ok = ok && (v2_hdr->nenum_meta   == 0 || v2_hdr->nenum_meta   == hdr->nenums);
                ok = ok && (v2_hdr->nfunc_meta   == 0 || v2_hdr->nfunc_meta   == hdr->nfuncs);
                has_v2 = ok;
            }
        }
    }

    if (!ok) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    RMod *m = (RMod *)calloc(1, sizeof(*m));
    if (!m) {
        munmap(map, size);
        close(fd);
        return NULL;
    }

    m->base        = base;
    m->size        = size;
    m->fd          = fd;
    m->hdr         = hdr;
    m->imports     = (const uint32_t *)(base + hdr->imports_off);
    m->structs     = (const RModStruct *)(base + hdr->structs_off);
    m->fields      = (const RModField *)(base + hdr->fields_off);
    m->enums       = (const RModEnum *)(base + hdr->enums_off);
    m->enum_cases  = (const RModEnumCase *)(base + hdr->enum_cases_off);
    m->funcs       = (const RModFunc *)(base + hdr->funcs_off);
    m->params      = (const RModParam *)(base + hdr->params_off);
    m->consts      = (const RModConst *)(base + hdr->consts_off);
    m->decl_ht     = (const RModDeclRef *)(base + hdr->decl_ht_off);
    m->strtab      = (const char *)(base + hdr->strtab_off);
    m->strtab_size = hdr->strtab_size;

    if (has_v2 && v2_hdr) {
        m->has_v2         = true;
        m->v2_hdr         = v2_hdr;
        m->generic_params = (const RMod2GenericParam *)(base + v2_hdr->generic_params_off);
        m->struct_meta    = v2_hdr->nstruct_meta ? (const RMod2StructMeta *)(base + v2_hdr->struct_meta_off) : NULL;
        m->enum_meta      = v2_hdr->nenum_meta   ? (const RMod2EnumMeta *)(base + v2_hdr->enum_meta_off)     : NULL;
        m->func_meta      = v2_hdr->nfunc_meta   ? (const RMod2FuncMeta *)(base + v2_hdr->func_meta_off)     : NULL;
        m->protocols      = (const RMod2Protocol *)(base + v2_hdr->protocols_off);
        m->proto_reqs     = (const RMod2ProtoReq *)(base + v2_hdr->proto_reqs_off);
        m->witness_tables = (const RMod2WitnessTable *)(base + v2_hdr->witness_tables_off);
        m->classes        = (const RMod2Class *)(base + v2_hdr->classes_off);
        m->class_fields   = (const RModField *)(base + v2_hdr->class_fields_off);
        m->vtable_entries = (const RMod2VTableEntry *)(base + v2_hdr->vtable_entries_off);
        m->extensions     = (const RMod2Extension *)(base + v2_hdr->extensions_off);
        m->members        = (const RMod2Member *)(base + v2_hdr->members_off);
        m->ext_params     = (const RModParam *)(base + v2_hdr->ext_params_off);
        m->view_props     = (const RMod2ViewProp *)(base + v2_hdr->view_props_off);
    }
    if (!valid_base_records(m) || !valid_decl_refs(m) || (m->has_v2 && !valid_extension_records(m))) {
        rmod_close(m);
        return NULL;
    }
    if (m->has_v2) m->idx = rmod_index_build(m);
    return m;
}

void rmod_close(RMod *m) {
    if (!m) return;
    rmod_index_free(m->idx);
    free(m->contents);
    if (m->base && m->size) munmap((void *)m->base, m->size);
    if (m->fd >= 0) close(m->fd);
    free(m);
}

/* Reuse the canonical writer and hash for a legacy module emitted by the
 * compiler. The string pool is copied so the input mapping can be closed
 * before the same path is reopened for writing. */
int rmod2_upgrade(const char *path) {
    RMod *m = rmod_open(path);
    if (!m) return -1;
    if (rmod_has_v2(m)) {
        rmod_close(m);
        return 0;
    }

    const RModHeader *h = m->hdr;
    int rc = -1;
    char *strings = malloc(h->strtab_size);
    const char **imports = calloc(h->nimports, sizeof(*imports));
    RModStructSpec *structs = calloc(h->nstructs, sizeof(*structs));
    RModFieldSpec *fields = calloc(h->nfields, sizeof(*fields));
    RModEnumSpec *enums = calloc(h->nenums, sizeof(*enums));
    RModEnumCaseSpec *cases = calloc(h->nenum_cases, sizeof(*cases));
    RModFuncSpec *funcs = calloc(h->nfuncs, sizeof(*funcs));
    RModParamSpec *params = calloc(h->nparams, sizeof(*params));
    RModConstSpec *consts = calloc(h->nconsts, sizeof(*consts));
    if (!strings || (h->nimports && !imports) || (h->nstructs && !structs) ||
        (h->nfields && !fields) || (h->nenums && !enums) || (h->nenum_cases && !cases) ||
        (h->nfuncs && !funcs) || (h->nparams && !params) || (h->nconsts && !consts)) goto done;

    memcpy(strings, m->strtab, h->strtab_size);
    for (uint32_t i = 0; i < h->nimports; ++i) imports[i] = strings + m->imports[i];
    for (uint32_t i = 0; i < h->nfields; ++i) {
        const RModField *f = &m->fields[i];
        fields[i] = (RModFieldSpec){strings + f->name_off, strings + f->type_off,
                                    f->byte_offset, f->size, f->align, f->is_let != 0};
    }
    for (uint32_t i = 0; i < h->nstructs; ++i) {
        const RModStruct *s = &m->structs[i];
        structs[i] = (RModStructSpec){
            strings + s->name_off, s->size, s->align, s->stride, s->extra_inhabitants, s->flags,
            strings + s->vwt_sym_off, strings + s->nominal_sym_off, strings + s->metadata_sym_off,
            strings + s->conformances_off, s->field_count ? fields + s->field_start : NULL,
            s->field_count
        };
    }
    for (uint32_t i = 0; i < h->nenum_cases; ++i) {
        const RModEnumCase *c = &m->enum_cases[i];
        cases[i] = (RModEnumCaseSpec){
            strings + c->name_off, strings + c->payload_type_off, strings + c->raw_value_off,
            c->tag, c->has_payload != 0, c->payload_size
        };
    }
    for (uint32_t i = 0; i < h->nenums; ++i) {
        const RModEnum *e = &m->enums[i];
        enums[i] = (RModEnumSpec){
            strings + e->name_off, strings + e->raw_type_off, e->size, e->align, e->stride,
            e->extra_inhabitants, e->tag_kind, e->tag_byte_offset, e->tag_size,
            e->num_payload_cases, e->num_empty_cases, e->flags, strings + e->vwt_sym_off,
            strings + e->nominal_sym_off, strings + e->metadata_sym_off, strings + e->conformances_off,
            e->case_count ? cases + e->case_start : NULL, e->case_count
        };
    }
    for (uint32_t i = 0; i < h->nparams; ++i) {
        const RModParam *p = &m->params[i];
        params[i] = (RModParamSpec){strings + p->label_off, strings + p->name_off,
                                    strings + p->type_off, p->flags};
    }
    for (uint32_t i = 0; i < h->nfuncs; ++i) {
        const RModFunc *f = &m->funcs[i];
        funcs[i] = (RModFuncSpec){
            strings + f->name_off, strings + f->return_type_off, strings + f->mangled_sym_off,
            f->flags, f->param_count ? params + f->param_start : NULL, f->param_count
        };
    }
    for (uint32_t i = 0; i < h->nconsts; ++i) {
        const RModConst *c = &m->consts[i];
        consts[i] = (RModConstSpec){
            strings + c->name_off, strings + c->type_off, strings + c->value_off,
            strings + c->mangled_sym_off, c->flags
        };
    }
    RMod2Spec spec = {.base = {
        strings + h->mod_name_off, strings + h->platform_off, strings + h->minos_off,
        imports, h->nimports, structs, h->nstructs, enums, h->nenums,
        funcs, h->nfuncs, consts, h->nconsts
    }};
    if (h->flags || rmod_compute_hash(&spec.base) != h->content_hash) goto done;
    rmod_close(m);
    m = NULL;
    rc = rmod2_write(path, &spec);
done:
    rmod_close(m);
    free(strings);
    free(imports);
    free(structs);
    free(fields);
    free(enums);
    free(cases);
    free(funcs);
    free(params);
    free(consts);
    return rc;
}

static const RModDeclRef *decl_ht_find(const RMod *m, const char *name, uint32_t want_kind) {
    if (!m || !name) return NULL;
    uint64_t h = hash_name_key(name);
    uint32_t mask = m->hdr->decl_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t idx = (uint32_t)h & mask;

    for (uint32_t probe = 0; probe < m->hdr->decl_ht_cap; ++probe) {
        const RModDeclRef *slot = &m->decl_ht[idx];
        if (slot->name_off == RMOD_EMPTY_SLOT) return NULL;
        if ((want_kind == 0 || slot->kind == want_kind) &&
            slot->hash_hi == hi && strcmp(rmod_str(m, slot->name_off), name) == 0)
            return slot;
        idx = (idx + 1u) & mask;
    }
    return NULL;
}

const RModDeclRef *rmod_find_decl(const RMod *m, const char *name) {
    return decl_ht_find(m, name, 0u);
}

const RMod2StructMeta *rmod_struct_meta(const RMod *m, uint32_t struct_idx) {
    if (!rmod_has_v2(m) || !m->struct_meta || struct_idx >= m->v2_hdr->nstruct_meta)
        return NULL;
    return &m->struct_meta[struct_idx];
}

const RMod2EnumMeta *rmod_enum_meta(const RMod *m, uint32_t enum_idx) {
    if (!rmod_has_v2(m) || !m->enum_meta || enum_idx >= m->v2_hdr->nenum_meta)
        return NULL;
    return &m->enum_meta[enum_idx];
}

const RMod2FuncMeta *rmod_func_meta(const RMod *m, uint32_t func_idx) {
    if (!rmod_has_v2(m) || !m->func_meta || func_idx >= m->v2_hdr->nfunc_meta)
        return NULL;
    return &m->func_meta[func_idx];
}

const RMod2Protocol *rmod_find_protocol(const RMod *m, const char *name) {
    if (!rmod_has_v2(m) || !name) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_PROTOCOL);
    if (!ref || ref->index >= m->v2_hdr->nprotocols) return NULL;
    return &m->protocols[ref->index];
}

const RMod2Class *rmod_find_class(const RMod *m, const char *name) {
    if (!rmod_has_v2(m) || !name) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_CLASS);
    if (!ref || ref->index >= m->v2_hdr->nclasses) return NULL;
    return &m->classes[ref->index];
}

const RMod2Extension *rmod_find_extensions(const RMod *m, const char *type_name, uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !type_name || m->v2_hdr->nextensions == 0) return NULL;

    /* O(1) hash lookup when index is built. */
    if (m->idx && m->idx->ext_ht) {
        uint64_t h = hash_name_key(type_name);
        uint32_t mask = m->idx->ext_ht_cap - 1u;
        uint32_t hi = (uint32_t)(h >> 32);
        uint32_t slot = (uint32_t)h & mask;
        for (;;) {
            const RModHtSlotRange *s = &m->idx->ext_ht[slot];
            if (s->start == RMOD_EMPTY_SLOT) return NULL;
            if (s->hash_hi == hi && s->start < m->v2_hdr->nextensions &&
                strcmp(rmod_str(m, m->extensions[s->start].extended_type_off), type_name) == 0) {
                if (out_count) *out_count = s->count;
                return &m->extensions[s->start];
            }
            slot = (slot + 1u) & mask;
        }
    }

    uint32_t n = m->v2_hdr->nextensions;
    /* Fallback binary search lower bound (rmod2_write guarantees extensions sorted). */
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const char *k = rmod_str(m, m->extensions[mid].extended_type_off);
        if (strcmp(k, type_name) < 0) lo = mid + 1u;
        else hi = mid;
    }
    if (lo >= n || strcmp(rmod_str(m, m->extensions[lo].extended_type_off), type_name) != 0)
        return NULL;

    uint32_t end = lo + 1u;
    while (end < n && strcmp(rmod_str(m, m->extensions[end].extended_type_off), type_name) == 0)
        end++;
    if (out_count) *out_count = end - lo;
    return &m->extensions[lo];
}

const RMod2WitnessTable *rmod_find_witness_table(const RMod *m, const char *type_name, const char *proto_name) {
    if (!rmod_has_v2(m) || !type_name || !proto_name) return NULL;
    if (m->idx && m->idx->wt_ht) {
        uint64_t h = hash_pair_str(type_name, proto_name);
        uint32_t mask = m->idx->wt_ht_cap - 1u;
        uint32_t hi = (uint32_t)(h >> 32);
        uint32_t slot = (uint32_t)h & mask;
        for (;;) {
            const RModHtSlotU32 *s = &m->idx->wt_ht[slot];
            if (s->value == RMOD_EMPTY_SLOT) return NULL;
            if (s->hash_hi == hi && s->value < m->v2_hdr->nwitness_tables) {
                const RMod2WitnessTable *wt = &m->witness_tables[s->value];
                if (strcmp(rmod_str(m, wt->conforming_type_off), type_name) == 0 &&
                    strcmp(rmod_str(m, wt->protocol_name_off), proto_name) == 0) {
                    return wt;
                }
            }
            slot = (slot + 1u) & mask;
        }
    }
    for (uint32_t i = 0; i < m->v2_hdr->nwitness_tables; i++) {
        const RMod2WitnessTable *wt = &m->witness_tables[i];
        if (strcmp(rmod_str(m, wt->conforming_type_off), type_name) == 0 &&
            strcmp(rmod_str(m, wt->protocol_name_off), proto_name) == 0)
            return wt;
    }
    return NULL;
}

/* ---------- Wave-21D O(1) Lookups & Cross-Module Layout Resolver ---------- */

const RModStruct *rmod_find_struct(const RMod *m, const char *name) {
    if (!m || !name || !name[0]) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_STRUCT);
    if (!ref || ref->index >= m->hdr->nstructs) return NULL;
    return &m->structs[ref->index];
}

const RModEnum *rmod_find_enum(const RMod *m, const char *name) {
    if (!m || !name || !name[0]) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_ENUM);
    if (!ref || ref->index >= m->hdr->nenums) return NULL;
    return &m->enums[ref->index];
}

const RModFunc *rmod_find_func(const RMod *m, const char *name) {
    if (!m || !name || !name[0]) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_FUNC);
    if (!ref || ref->index >= m->hdr->nfuncs) return NULL;
    return &m->funcs[ref->index];
}

const RModConst *rmod_find_const(const RMod *m, const char *name) {
    if (!m || !name || !name[0]) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_CONST);
    if (!ref) ref = decl_ht_find(m, name, RMOD_DECL_TYPEALIAS);
    if (!ref || ref->index >= m->hdr->nconsts) return NULL;
    return &m->consts[ref->index];
}

const RMod2Member *rmod_find_member(const RMod *m, const char *type_name,
                                    const char *member_name, bool want_static) {
    if (!rmod_has_v2(m) || !type_name || !member_name || !member_name[0]) return NULL;

    /* Fast O(1) path via in-memory member index (preserves struct -> enum -> ext order). */
    if (m->idx && m->idx->mem_ht) {
        uint32_t nid = rmod_mem_ht_head(m, type_name, member_name);
        while (nid != RMOD_EMPTY_SLOT) {
            const RModMemberNode *nd = &m->idx->mem_nodes[nid];
            const RMod2Member *mb = &m->members[nd->member_idx];
            bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static &&
                strcmp(rmod_mem_node_owner_name(m, nd), type_name) == 0 &&
                strcmp(rmod_str(m, mb->name_off), member_name) == 0) {
                return mb;
            }
            nid = nd->next;
        }
        return NULL;
    }

    /* Fallback if index is absent. */
    const RModDeclRef *sref = decl_ht_find(m, type_name, RMOD_DECL_STRUCT);
    if (sref && sref->index < m->v2_hdr->nstruct_meta && m->struct_meta) {
        const RMod2StructMeta *sm = &m->struct_meta[sref->index];
        for (uint32_t j = 0; j < sm->member_count; j++) {
            const RMod2Member *mb = &m->members[sm->member_start + j];
            bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static && strcmp(rmod_str(m, mb->name_off), member_name) == 0)
                return mb;
        }
    }

    const RModDeclRef *eref = decl_ht_find(m, type_name, RMOD_DECL_ENUM);
    if (eref && eref->index < m->v2_hdr->nenum_meta && m->enum_meta) {
        const RMod2EnumMeta *em = &m->enum_meta[eref->index];
        for (uint32_t j = 0; j < em->member_count; j++) {
            const RMod2Member *mb = &m->members[em->member_start + j];
            bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static && strcmp(rmod_str(m, mb->name_off), member_name) == 0)
                return mb;
        }
    }

    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        for (uint32_t j = 0; j < exts[i].member_count; j++) {
            const RMod2Member *mb = &m->members[exts[i].member_start + j];
            bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static && strcmp(rmod_str(m, mb->name_off), member_name) == 0)
                return mb;
        }
    }
    return NULL;
}

const RMod2Member *rmod_find_static_let(const RMod *m, const char *type_name,
                                        const char *member_name) {
    const RMod2Member *mb = rmod_find_member(m, type_name, member_name, true);
    if (mb && (mb->kind == RMOD2_MEMBER_LET || mb->kind == RMOD2_MEMBER_VAR))
        return mb;
    return NULL;
}

const char *rmod_find_typealias(const RMod *m, const char *name) {
    if (!m || !name || !name[0]) return NULL;
    /* Fast O(1) path for top-level (or pre-qualified) typealias in decl_ht. */
    const RModDeclRef *ref = decl_ht_find(m, name, RMOD_DECL_TYPEALIAS);
    if (ref && ref->index < m->hdr->nconsts) {
        const RModConst *c = &m->consts[ref->index];
        const char *tgt = rmod_str(m, c->type_off);
        return (tgt && tgt[0]) ? tgt : rmod_str(m, c->value_off);
    }
    /* Nested typealias "Owner.Alias" inside struct_meta / enum_meta / extensions. */
    const char *dot = strrchr(name, '.');
    if (dot && dot > name && dot[1] != '\0' && rmod_has_v2(m)) {
        size_t owner_len = (size_t)(dot - name);
        if (owner_len < 256) {
            char owner[256];
            memcpy(owner, name, owner_len);
            owner[owner_len] = '\0';
            const char *member = dot + 1;
            const RMod2Member *mb = rmod_find_member(m, owner, member, false);
            if (!mb) mb = rmod_find_member(m, owner, member, true);
            if (mb && mb->kind == RMOD2_MEMBER_TYPEALIAS) {
                const char *tgt = rmod_str(m, mb->type_or_ret_off);
                if (tgt && tgt[0]) return tgt;
            }
        }
    }
    return NULL;
}

static bool rmod_is_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static const char *rmod_trim_ws(const char *s, size_t *io_len) {
    size_t len = *io_len;
    while (len > 0 && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) {
        s++;
        len--;
    }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\n' || s[len - 1] == '\r')) {
        len--;
    }
    *io_len = len;
    return s;
}

static bool rmod_has_matching_outer_parens(const char *s, size_t len) {
    if (len < 2 || s[0] != '(' || s[len - 1] != ')') return false;
    int depth = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '(') depth++;
        else if (s[i] == ')') {
            depth--;
            if (depth == 0 && i + 1 < len) return false;
        }
    }
    return depth == 0;
}

static bool rmod_strip_prefix_attrs(const char **io_s, size_t *io_len,
                                    bool *out_esc, bool *out_send, bool *out_main) {
    const char *s = *io_s;
    size_t len = *io_len;
    bool changed = true;
    while (changed && len > 0) {
        changed = false;
        s = rmod_trim_ws(s, &len);
        if (len > 1 && s[0] == '@') {
            size_t i = 1;
            while (i < len && (rmod_is_ident_char(s[i]) || s[i] == '.')) i++;
            size_t aname_len = i - 1;
            const char *aname = s + 1;
            if (aname_len == 8 && memcmp(aname, "escaping", 8) == 0) {
                if (out_esc) *out_esc = true;
            } else if (aname_len == 8 && memcmp(aname, "Sendable", 8) == 0) {
                if (out_send) *out_send = true;
            } else if (aname_len == 9 && memcmp(aname, "MainActor", 9) == 0) {
                if (out_main) *out_main = true;
            }
            /* Skip optional attribute argument list: e.g. @convention(swift) */
            while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
            if (i < len && s[i] == '(') {
                int depth = 0;
                while (i < len) {
                    if (s[i] == '(') depth++;
                    else if (s[i] == ')') { depth--; i++; if (depth == 0) break; continue; }
                    i++;
                }
            }
            s += i;
            len -= i;
            changed = true;
            continue;
        }
        static const char *const k_kw[] = {
            "inout ", "borrowing ", "consuming ", "sending ", "nonisolated "
        };
        for (size_t k = 0; k < sizeof(k_kw) / sizeof(k_kw[0]); k++) {
            size_t kl = strlen(k_kw[k]);
            if (len > kl && memcmp(s, k_kw[k], kl) == 0) {
                s += kl;
                len -= kl;
                changed = true;
                break;
            }
        }
    }
    s = rmod_trim_ws(s, &len);
    *io_s = s;
    *io_len = len;
    return true;
}

bool rmod_parse_func_type_str(const char *type_str,
                              bool *out_escaping, bool *out_sendable,
                              bool *out_main_actor, bool *out_async,
                              bool *out_throws, bool *out_optional) {
    bool is_esc = false, is_send = false, is_main = false;
    bool is_async = false, is_throws = false, is_opt = false;
    if (out_escaping) *out_escaping = false;
    if (out_sendable) *out_sendable = false;
    if (out_main_actor) *out_main_actor = false;
    if (out_async) *out_async = false;
    if (out_throws) *out_throws = false;
    if (out_optional) *out_optional = false;
    if (!type_str || !type_str[0]) return false;

    const char *s = type_str;
    size_t len = strlen(s);
    s = rmod_trim_ws(s, &len);

    /* Handle Optional<(...) -> ...> */
    if (len > 10 && memcmp(s, "Optional<", 9) == 0 && s[len - 1] == '>') {
        is_opt = true;
        s += 9;
        len -= 10;
        s = rmod_trim_ws(s, &len);
    }
    /* Strip trailing '?' / '!' */
    while (len > 0 && (s[len - 1] == '?' || s[len - 1] == '!')) {
        is_opt = true;
        len--;
        s = rmod_trim_ws(s, &len);
    }
    /* Strip outer attributes and redundant parens */
    for (int iter = 0; iter < 4; iter++) {
        rmod_strip_prefix_attrs(&s, &len, &is_esc, &is_send, &is_main);
        if (rmod_has_matching_outer_parens(s, len)) {
            /* Only unwrap if there is a top-level '->' inside (not parameter tuple). */
            const char *in = s + 1;
            size_t in_len = len - 2;
            int depth = 0;
            bool has_arrow_in = false;
            for (size_t i = 0; i + 1 < in_len; i++) {
                char c = in[i];
                if (c == '(' || c == '[' || c == '<') depth++;
                else if (c == ')' || c == ']' || c == '>') depth--;
                else if (depth == 0 && c == '-' && in[i + 1] == '>') {
                    has_arrow_in = true;
                    break;
                }
            }
            if (has_arrow_in) {
                s = in;
                len = in_len;
                continue;
            }
        }
        break;
    }

    /* Scan for top-level '->' and collect async / throws / typed throws keywords before it */
    int depth = 0;
    size_t arrow_pos = SIZE_MAX;
    for (size_t i = 0; i + 1 < len; i++) {
        char c = s[i];
        if (c == '(' || c == '[' || c == '<') depth++;
        else if (c == ')' || c == ']' || c == '>') depth--;
        else if (depth == 0 && c == '-' && s[i + 1] == '>') {
            arrow_pos = i;
            break;
        }
    }
    if (arrow_pos == SIZE_MAX) return false;

    /* Check keywords between closing ')' of params and '->' */
    size_t close_p = 0;
    depth = 0;
    for (size_t i = 0; i < arrow_pos; i++) {
        if (s[i] == '(') depth++;
        else if (s[i] == ')') { depth--; if (depth == 0) close_p = i + 1; }
    }
    if (close_p < arrow_pos) {
        const char *mid = s + close_p;
        size_t mlen = arrow_pos - close_p;
        for (size_t i = 0; i < mlen; i++) {
            if (i + 5 <= mlen && memcmp(mid + i, "async", 5) == 0 &&
                (i == 0 || !rmod_is_ident_char(mid[i - 1])) &&
                (i + 5 == mlen || !rmod_is_ident_char(mid[i + 5]))) {
                is_async = true;
            }
            if (i + 6 <= mlen && memcmp(mid + i, "throws", 6) == 0 &&
                (i == 0 || !rmod_is_ident_char(mid[i - 1])) &&
                (i + 6 == mlen || !rmod_is_ident_char(mid[i + 6]))) {
                is_throws = true;
            }
            if (i + 8 <= mlen && memcmp(mid + i, "rethrows", 8) == 0 &&
                (i == 0 || !rmod_is_ident_char(mid[i - 1])) &&
                (i + 8 == mlen || !rmod_is_ident_char(mid[i + 8]))) {
                is_throws = true;
            }
        }
    }

    if (out_escaping) *out_escaping = is_esc;
    if (out_sendable) *out_sendable = is_send;
    if (out_main_actor) *out_main_actor = is_main;
    if (out_async) *out_async = is_async;
    if (out_throws) *out_throws = is_throws;
    if (out_optional) *out_optional = is_opt;
    return true;
}

static const uint8_t *rmod_contents(const RMod *m);

/* What a struct or enum of `m` answers about its contents; `node` is its place in rmod_contents. */
static bool rmod_decl_nontrivial(const RMod *m, const RModDeclRef *ref, uint32_t node,
                                 bool *out_nontrivial, const RModDeclRef **out_decl) {
    if (out_decl) *out_decl = ref;
    if (!out_nontrivial) return true;
    *out_nontrivial = false;
    if (out_decl) return true;
    const uint8_t *contents = rmod_contents(m);
    if (!contents) return false;
    *out_nontrivial = contents[node] != 0;
    return true;
}

/* With `out_decl`, a type that is a struct or enum of `m` answers with its declaration, and *out_nontrivial then
 * leaves out what that declaration holds: rmod_contents puts these answers together. */
static bool rmod_resolve_layout_rec(const RMod *m, const char *type_name, int depth,
                                    uint32_t *out_size, uint32_t *out_align,
                                    uint32_t *out_stride, uint32_t *out_xi,
                                    bool *out_nontrivial, const RModDeclRef **out_decl) {
    if (!type_name || !type_name[0] || depth > 8) return false;
    const char *s = type_name;
    size_t len = strlen(s);
    s = rmod_trim_ws(s, &len);
    if (len == 0) return false;

    /* Copy trimmed name into stack buffer for comparisons & lookups */
    if (len >= 512) return false;
    char buf[512];
    memcpy(buf, s, len);
    buf[len] = '\0';

    /* Strip leading Swift attributes (@escaping, @Sendable, @MainActor, inout, borrowing, consuming) */
    {
        const char *ts = buf;
        size_t tlen = len;
        rmod_strip_prefix_attrs(&ts, &tlen, NULL, NULL, NULL);
        if (tlen != len && tlen > 0) {
            memmove(buf, ts, tlen);
            buf[tlen] = '\0';
            len = tlen;
        }
    }

    /* Function / closure types (including optional closures): 16B / 8A, fn_ptr==0 nil */
    bool c_esc = false, c_send = false, c_main = false, c_async = false, c_throws = false, c_opt = false;
    if (rmod_parse_func_type_str(buf, &c_esc, &c_send, &c_main, &c_async, &c_throws, &c_opt)) {
        if (out_size) *out_size = 16;
        if (out_align) *out_align = 8;
        if (out_stride) *out_stride = 16;
        if (out_xi) *out_xi = c_opt ? 0x7FFFFFFEu : 0x7FFFFFFFu;
        if (out_nontrivial) *out_nontrivial = true;
        return true;
    }

    /* Strip leading "Swift." qualifier for builtin/container checks */
    const char *p = buf;
    size_t plen = len;
    if (plen > 6 && memcmp(p, "Swift.", 6) == 0) { p += 6; plen -= 6; }

    /* Optional<T> or T? / T! */
    if (plen > 10 && memcmp(p, "Optional<", 9) == 0 && p[plen - 1] == '>') {
        char inner[512];
        size_t ilen = plen - 10;
        memcpy(inner, p + 9, ilen);
        inner[ilen] = '\0';
        uint32_t sz = 0, al = 1, st = 0, xi = 0;
        bool nt = false;
        if (!rmod_resolve_layout_rec(m, inner, depth + 1, &sz, &al, &st, &xi, &nt, out_decl)) return false;
        if (xi > 0) {
            if (out_size) *out_size = sz;
            if (out_align) *out_align = al;
            if (out_stride) *out_stride = st;
            if (out_xi) *out_xi = xi - 1u;
        } else {
            uint32_t osz = sz + 1u;
            if (out_size) *out_size = osz;
            if (out_align) *out_align = al;
            if (out_stride) *out_stride = align_up(osz, al ? al : 1u);
            if (out_xi) *out_xi = 254u;
        }
        if (out_nontrivial) *out_nontrivial = nt;
        return true;
    }
    if (len > 1 && (buf[len - 1] == '?' || buf[len - 1] == '!')) {
        buf[len - 1] = '\0';
        uint32_t sz = 0, al = 1, st = 0, xi = 0;
        bool nt = false;
        if (!rmod_resolve_layout_rec(m, buf, depth + 1, &sz, &al, &st, &xi, &nt, out_decl)) return false;
        if (xi > 0) {
            if (out_size) *out_size = sz;
            if (out_align) *out_align = al;
            if (out_stride) *out_stride = st;
            if (out_xi) *out_xi = xi - 1u;
        } else {
            uint32_t osz = sz + 1u;
            if (out_size) *out_size = osz;
            if (out_align) *out_align = al;
            if (out_stride) *out_stride = align_up(osz, al ? al : 1u);
            if (out_xi) *out_xi = 254u;
        }
        if (out_nontrivial) *out_nontrivial = nt;
        return true;
    }

    /* Array / Dictionary / Set containers: 8B ARC pointer, xi = 0x7FFFFFFF */
    if ((len >= 2 && buf[0] == '[' && buf[len - 1] == ']') ||
        (plen > 6 && memcmp(p, "Array<", 6) == 0 && p[plen - 1] == '>') ||
        (plen > 11 && memcmp(p, "Dictionary<", 11) == 0 && p[plen - 1] == '>') ||
        (plen > 4 && memcmp(p, "Set<", 4) == 0 && p[plen - 1] == '>')) {
        if (out_size) *out_size = 8;
        if (out_align) *out_align = 8;
        if (out_stride) *out_stride = 8;
        if (out_xi) *out_xi = 0x7FFFFFFFu;
        if (out_nontrivial) *out_nontrivial = true;
        return true;
    }

    /* Built-in Swift primitives (exact Swift 6.4.4 arm64 layouts) */
    uint32_t sz = 0, al = 0, st = 0, xi = 0;
    bool nt = false, matched = true;
    if (strcmp(p, "Void") == 0 || strcmp(p, "()") == 0 || strcmp(p, "Never") == 0) {
        sz = 0; al = 1; st = 1; xi = 0; nt = false;
    } else if (strcmp(p, "Bool") == 0) {
        sz = 1; al = 1; st = 1; xi = 254; nt = false;
    } else if (strcmp(p, "Int8") == 0 || strcmp(p, "UInt8") == 0) {
        sz = 1; al = 1; st = 1; xi = 0; nt = false;
    } else if (strcmp(p, "Int16") == 0 || strcmp(p, "UInt16") == 0) {
        sz = 2; al = 2; st = 2; xi = 0; nt = false;
    } else if (strcmp(p, "Int32") == 0 || strcmp(p, "UInt32") == 0 || strcmp(p, "Float") == 0 ||
               strcmp(p, "Unicode.Scalar") == 0 || strcmp(p, "UnicodeScalar") == 0) {
        sz = 4; al = 4; st = 4; xi = 0; nt = false;
    } else if (strcmp(p, "Int") == 0 || strcmp(p, "Int64") == 0 ||
               strcmp(p, "UInt") == 0 || strcmp(p, "UInt64") == 0 ||
               strcmp(p, "Double") == 0 || strcmp(p, "CGFloat") == 0 ||
               strcmp(p, "CoreGraphics.CGFloat") == 0) {
        sz = 8; al = 8; st = 8; xi = 0; nt = false;
    } else if (strcmp(p, "String") == 0 || strcmp(p, "Character") == 0 || strcmp(p, "Substring") == 0) {
        sz = 16; al = 8; st = 16; xi = 0x7FFFFFFFu; nt = true;
    } else if (strcmp(p, "StaticString") == 0) {
        sz = 17; al = 8; st = 24; xi = 0; nt = false;
    } else if (strcmp(p, "Any") == 0) {
        sz = 32; al = 8; st = 32; xi = 0x7FFFFFFFu; nt = true;
    } else if (strcmp(p, "AnyObject") == 0) {
        sz = 8; al = 8; st = 8; xi = 0x7FFFFFFFu; nt = true;
    } else {
        matched = false;
    }
    if (matched) {
        if (out_size) *out_size = sz;
        if (out_align) *out_align = al;
        if (out_stride) *out_stride = st;
        if (out_xi) *out_xi = xi;
        if (out_nontrivial) *out_nontrivial = nt;
        return true;
    }

    /* Module-local O(1) lookups (handles top-level and qualified "Outer.Inner" names). */
    if (m) {
        const char *q = buf;
        const char *mod_name = rmod_str(m, m->hdr->mod_name_off);
        if (mod_name && mod_name[0]) {
            size_t ml = strlen(mod_name);
            if (len > ml + 1 && memcmp(q, mod_name, ml) == 0 && q[ml] == '.') {
                q += ml + 1;
            }
        }
        const RModDeclRef *ref = rmod_find_decl(m, q);
        if (ref) {
            if (ref->kind == RMOD_DECL_STRUCT && ref->index < m->hdr->nstructs) {
                const RModStruct *rs = &m->structs[ref->index];
                if (out_size) *out_size = rs->size;
                if (out_align) *out_align = rs->align ? rs->align : 1u;
                if (out_stride) *out_stride = rs->stride ? rs->stride : rs->size;
                if (out_xi) *out_xi = rs->extra_inhabitants;
                return rmod_decl_nontrivial(m, ref, ref->index, out_nontrivial, out_decl);
            }
            if (ref->kind == RMOD_DECL_ENUM && ref->index < m->hdr->nenums) {
                const RModEnum *re = &m->enums[ref->index];
                if (out_size) *out_size = re->size;
                if (out_align) *out_align = re->align ? re->align : 1u;
                if (out_stride) *out_stride = re->stride ? re->stride : re->size;
                if (out_xi) *out_xi = re->extra_inhabitants;
                return rmod_decl_nontrivial(m, ref, m->hdr->nstructs + ref->index, out_nontrivial, out_decl);
            }
            if (ref->kind == RMOD_DECL_CLASS) {
                if (out_size) *out_size = 8;
                if (out_align) *out_align = 8;
                if (out_stride) *out_stride = 8;
                if (out_xi) *out_xi = 0x7FFFFFFFu;
                if (out_nontrivial) *out_nontrivial = true;
                return true;
            }
            if (ref->kind == RMOD_DECL_TYPEALIAS && ref->index < m->hdr->nconsts) {
                const RModConst *c = &m->consts[ref->index];
                const char *tgt = rmod_str(m, c->type_off);
                if (!tgt || !tgt[0]) tgt = rmod_str(m, c->value_off);
                return rmod_resolve_layout_rec(m, tgt, depth + 1,
                                               out_size, out_align, out_stride, out_xi, out_nontrivial, out_decl);
            }
        }
        /* Check nested typealias "Owner.Alias" inside struct_meta / enum_meta / extensions */
        const char *alias_tgt = rmod_find_typealias(m, q);
        if (alias_tgt && alias_tgt[0]) {
            return rmod_resolve_layout_rec(m, alias_tgt, depth + 1,
                                           out_size, out_align, out_stride, out_xi, out_nontrivial, out_decl);
        }
    }
    return false;
}

typedef struct RModHeldIn { uint32_t holder, next; } RModHeldIn; /* a declaration holds a value of another one */

/* What one stored type adds: `holder` becomes nontrivial at once, or as soon as the declaration of the type is. */
static void rmod_contents_add(const RMod *m, const char *type, uint32_t holder, uint8_t *contents,
                              uint32_t *held, RModHeldIn *edges, uint32_t *nedges) {
    const RModDeclRef *decl = NULL;
    bool nt = false;
    if (contents[holder] || !rmod_resolve_layout_rec(m, type, 1, NULL, NULL, NULL, NULL, &nt, &decl)) return;
    if (nt) { contents[holder] = 1; return; }
    if (!decl) return;
    uint32_t node = decl->kind == RMOD_DECL_ENUM ? m->hdr->nstructs + decl->index : decl->index;
    edges[*nedges] = (RModHeldIn){ holder, held[node] };
    held[node] = ++*nedges; /* 0 ends a list */
}

/* One byte for each struct, then one for each enum of `m`: does a copy have to retain something? Made once for the
 * whole module, on the first question: every stored type is read once, then the answer goes from the declarations
 * that hold a reference to all that hold a value of them. So the time does not grow with the nesting, and a type
 * that holds itself (an indirect enum) needs nothing special. NULL: no memory. */
static const uint8_t *rmod_contents(const RMod *m) {
    uint8_t **slot = &((RMod *)m)->contents, *known = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (known) return known;
    size_t nstructs = m->hdr->nstructs, n = nstructs + m->hdr->nenums, stored = 0;
    for (uint32_t i = 0; i < m->hdr->nstructs; i++) stored += m->structs[i].field_count;
    for (uint32_t i = 0; i < m->hdr->nenums; i++) stored += m->enums[i].case_count;
    if (n > UINT32_MAX || stored >= UINT32_MAX) return NULL;
    uint8_t *contents = calloc(n + 1, 1);
    uint32_t *held = calloc(n + 1, sizeof(*held)), *work = malloc((n + 1) * sizeof(*work)), nwork = 0, nedges = 0;
    RModHeldIn *edges = malloc((stored + 1) * sizeof(*edges));
    if (contents && held && work && edges) {
        for (uint32_t i = 0; i < m->hdr->nstructs; i++)
            for (uint32_t j = 0; j < m->structs[i].field_count; j++)
                rmod_contents_add(m, rmod_str(m, m->fields[m->structs[i].field_start + j].type_off), i, contents,
                                  held, edges, &nedges);
        for (uint32_t i = 0; i < m->hdr->nenums; i++)
            for (uint32_t j = 0; j < m->enums[i].case_count; j++) {
                const RModEnumCase *rc = &m->enum_cases[m->enums[i].case_start + j];
                if (rc->has_payload)
                    rmod_contents_add(m, rmod_str(m, rc->payload_type_off), (uint32_t)nstructs + i, contents, held,
                                      edges, &nedges);
            }
        for (uint32_t i = 0; i < n; i++) if (contents[i]) work[nwork++] = i;
        while (nwork) /* each declaration comes here once, when it becomes nontrivial */
            for (uint32_t e = held[work[--nwork]]; e; e = edges[e - 1].next)
                if (!contents[edges[e - 1].holder]) {
                    contents[edges[e - 1].holder] = 1;
                    work[nwork++] = edges[e - 1].holder;
                }
    } else {
        free(contents);
        contents = NULL;
    }
    free(held); free(work); free(edges);
    if (!contents) return NULL;
    if (__atomic_compare_exchange_n(slot, &known, contents, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return contents;
    free(contents); /* another thread was first */
    return known;
}

bool rmod_resolve_type_layout(const RMod *m, const char *type_name,
                              uint32_t *out_size, uint32_t *out_align,
                              uint32_t *out_stride, uint32_t *out_xi,
                              bool *out_nontrivial) {
    return rmod_resolve_layout_rec(m, type_name, 0,
                                   out_size, out_align, out_stride, out_xi, out_nontrivial, NULL);
}

bool rmod_type_is_nontrivial(const RMod *m, const char *type_name) {
    bool nt = false;
    (void)rmod_resolve_layout_rec(m, type_name, 0, NULL, NULL, NULL, NULL, &nt, NULL);
    return nt;
}

/* ---------- Wave-23F O(1) Protocol Requirement, Generic & Extension Helpers ---------- */

static const RMod2GenericParam *generic_slice(const RMod *m, uint32_t start, uint32_t count,
                                              uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || count == 0) return NULL;
    if (start > m->v2_hdr->ngeneric_params || count > m->v2_hdr->ngeneric_params - start)
        return NULL;
    if (out_count) *out_count = count;
    return &m->generic_params[start];
}

static const RModParam *ext_param_slice(const RMod *m, uint32_t start, uint32_t count,
                                        uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || count == 0) return NULL;
    if (start > m->v2_hdr->next_params || count > m->v2_hdr->next_params - start)
        return NULL;
    if (out_count) *out_count = count;
    return &m->ext_params[start];
}

const RMod2GenericParam *rmod_decl_generics(const RMod *m, RMod2OwnerKind owner_kind,
                                            uint32_t owner_idx, uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m)) return NULL;
    const RMod2ExtHeader *v2 = m->v2_hdr;
    switch (owner_kind) {
    case RMOD2_OWNER_STRUCT:
        if (!m->struct_meta || owner_idx >= v2->nstruct_meta) return NULL;
        return generic_slice(m, m->struct_meta[owner_idx].generic_start,
                             m->struct_meta[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_ENUM:
        if (!m->enum_meta || owner_idx >= v2->nenum_meta) return NULL;
        return generic_slice(m, m->enum_meta[owner_idx].generic_start,
                             m->enum_meta[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_FUNC:
        if (!m->func_meta || owner_idx >= v2->nfunc_meta) return NULL;
        return generic_slice(m, m->func_meta[owner_idx].generic_start,
                             m->func_meta[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_PROTOCOL:
        if (owner_idx >= v2->nprotocols) return NULL;
        return generic_slice(m, m->protocols[owner_idx].generic_start,
                             m->protocols[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_PROTO_REQ:
        if (owner_idx >= v2->nproto_reqs) return NULL;
        return generic_slice(m, m->proto_reqs[owner_idx].generic_start,
                             m->proto_reqs[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_CLASS:
        if (owner_idx >= v2->nclasses) return NULL;
        return generic_slice(m, m->classes[owner_idx].generic_start,
                             m->classes[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_VTABLE:
        if (owner_idx >= v2->nvtable_entries) return NULL;
        return generic_slice(m, m->vtable_entries[owner_idx].generic_start,
                             m->vtable_entries[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_EXTENSION:
        if (owner_idx >= v2->nextensions) return NULL;
        return generic_slice(m, m->extensions[owner_idx].generic_start,
                             m->extensions[owner_idx].generic_count, out_count);
    case RMOD2_OWNER_MEMBER:
        if (owner_idx >= v2->nmembers) return NULL;
        return generic_slice(m, m->members[owner_idx].generic_start,
                             m->members[owner_idx].generic_count, out_count);
    default:
        return NULL;
    }
}

const RMod2GenericParam *rmod_type_generics(const RMod *m, const char *type_name,
                                            uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !type_name || !type_name[0]) return NULL;
    const RModDeclRef *ref = rmod_find_decl(m, type_name);
    if (!ref) return NULL;
    switch (ref->kind) {
    case RMOD_DECL_STRUCT:   return rmod_decl_generics(m, RMOD2_OWNER_STRUCT, ref->index, out_count);
    case RMOD_DECL_ENUM:     return rmod_decl_generics(m, RMOD2_OWNER_ENUM, ref->index, out_count);
    case RMOD_DECL_CLASS:    return rmod_decl_generics(m, RMOD2_OWNER_CLASS, ref->index, out_count);
    case RMOD_DECL_PROTOCOL: return rmod_decl_generics(m, RMOD2_OWNER_PROTOCOL, ref->index, out_count);
    default: return NULL;
    }
}

const RMod2GenericParam *rmod_func_generics(const RMod *m, const char *func_name,
                                            uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !func_name || !func_name[0]) return NULL;
    const RModDeclRef *ref = decl_ht_find(m, func_name, RMOD_DECL_FUNC);
    if (!ref) return NULL;
    return rmod_decl_generics(m, RMOD2_OWNER_FUNC, ref->index, out_count);
}

const RMod2GenericParam *rmod_ext_generics(const RMod *m, const RMod2Extension *ext,
                                           uint32_t *out_count) {
    if (!ext) { if (out_count) *out_count = 0; return NULL; }
    return generic_slice(m, ext->generic_start, ext->generic_count, out_count);
}

const RMod2GenericParam *rmod_member_generics(const RMod *m, const RMod2Member *mb,
                                              uint32_t *out_count) {
    if (!mb) { if (out_count) *out_count = 0; return NULL; }
    return generic_slice(m, mb->generic_start, mb->generic_count, out_count);
}

const RMod2GenericParam *rmod_proto_req_generics(const RMod *m, const RMod2ProtoReq *req,
                                                 uint32_t *out_count) {
    if (!req) { if (out_count) *out_count = 0; return NULL; }
    return generic_slice(m, req->generic_start, req->generic_count, out_count);
}

const RMod2GenericParam *rmod_find_generic_param(const RMod *m, RMod2OwnerKind owner_kind,
                                                 uint32_t owner_idx, const char *param_name) {
    if (!param_name || !param_name[0]) return NULL;
    uint32_t count = 0;
    const RMod2GenericParam *gs = rmod_decl_generics(m, owner_kind, owner_idx, &count);
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(rmod_str(m, gs[i].name_off), param_name) == 0) return &gs[i];
    }
    return NULL;
}

bool rmod_generic_param_conforms(const RMod *m, const RMod2GenericParam *gp,
                                 const char *constraint) {
    if (!m || !gp || !constraint || !constraint[0]) return false;
    return rmod_token_list_contains(rmod_str(m, gp->constraints_off), constraint, true);
}

const char *rmod_decl_where_clause(const RMod *m, RMod2OwnerKind owner_kind, uint32_t owner_idx) {
    if (!rmod_has_v2(m)) return "";
    const RMod2ExtHeader *v2 = m->v2_hdr;
    switch (owner_kind) {
    case RMOD2_OWNER_STRUCT:
        if (!m->struct_meta || owner_idx >= v2->nstruct_meta) return "";
        return rmod_str(m, m->struct_meta[owner_idx].where_clause_off);
    case RMOD2_OWNER_ENUM:
        if (!m->enum_meta || owner_idx >= v2->nenum_meta) return "";
        return rmod_str(m, m->enum_meta[owner_idx].where_clause_off);
    case RMOD2_OWNER_FUNC:
        if (!m->func_meta || owner_idx >= v2->nfunc_meta) return "";
        return rmod_str(m, m->func_meta[owner_idx].where_clause_off);
    case RMOD2_OWNER_PROTOCOL:
        if (owner_idx >= v2->nprotocols) return "";
        return rmod_str(m, m->protocols[owner_idx].where_clause_off);
    case RMOD2_OWNER_PROTO_REQ:
        if (owner_idx >= v2->nproto_reqs) return "";
        return rmod_str(m, m->proto_reqs[owner_idx].where_clause_off);
    case RMOD2_OWNER_CLASS:
        if (owner_idx >= v2->nclasses) return "";
        return rmod_str(m, m->classes[owner_idx].where_clause_off);
    case RMOD2_OWNER_EXTENSION:
        if (owner_idx >= v2->nextensions) return "";
        return rmod_str(m, m->extensions[owner_idx].where_clause_off);
    case RMOD2_OWNER_MEMBER:
        if (owner_idx >= v2->nmembers) return "";
        return rmod_str(m, m->members[owner_idx].where_clause_off);
    default:
        return "";
    }
}

const RMod2ProtoReq *rmod_proto_reqs(const RMod *m, const RMod2Protocol *proto,
                                     uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !proto || proto->req_count == 0) return NULL;
    if (proto->req_start > m->v2_hdr->nproto_reqs ||
        proto->req_count > m->v2_hdr->nproto_reqs - proto->req_start)
        return NULL;
    if (out_count) *out_count = proto->req_count;
    return &m->proto_reqs[proto->req_start];
}

static uint32_t rmod_preq_ht_head(const RMod *m, uint32_t proto_idx, const char *req_name) {
    if (!m || !m->idx || !m->idx->preq_ht || !req_name) return RMOD_EMPTY_SLOT;
    uint64_t h = hash_idx_str(proto_idx, req_name);
    uint32_t mask = m->idx->preq_ht_cap - 1u;
    uint32_t hi = (uint32_t)(h >> 32);
    uint32_t slot = (uint32_t)h & mask;
    for (;;) {
        const RModHtSlotU32 *s = &m->idx->preq_ht[slot];
        if (s->value == RMOD_EMPTY_SLOT) return RMOD_EMPTY_SLOT;
        if (s->hash_hi == hi && m->idx->preq_owner[s->value] == proto_idx &&
            strcmp(rmod_str(m, m->proto_reqs[s->value].name_off), req_name) == 0) {
            return s->value;
        }
        slot = (slot + 1u) & mask;
    }
}

const RMod2ProtoReq *rmod_find_proto_req(const RMod *m, const char *proto_name,
                                         const char *req_name) {
    if (!rmod_has_v2(m) || !proto_name || !req_name || !req_name[0]) return NULL;
    const RMod2Protocol *p = rmod_find_protocol(m, proto_name);
    if (!p) return NULL;
    uint32_t pi = (uint32_t)(p - m->protocols);
    if (m->idx && m->idx->preq_ht) {
        uint32_t ri = rmod_preq_ht_head(m, pi, req_name);
        return (ri != RMOD_EMPTY_SLOT) ? &m->proto_reqs[ri] : NULL;
    }
    uint32_t n = 0;
    const RMod2ProtoReq *reqs = rmod_proto_reqs(m, p, &n);
    for (uint32_t i = 0; i < n; i++) {
        if (strcmp(rmod_str(m, reqs[i].name_off), req_name) == 0) return &reqs[i];
    }
    return NULL;
}

const RMod2ProtoReq *rmod_find_proto_req_kind(const RMod *m, const char *proto_name,
                                              const char *req_name, uint32_t kind,
                                              bool want_static) {
    if (!rmod_has_v2(m) || !proto_name || !req_name || !req_name[0]) return NULL;
    const RMod2Protocol *p = rmod_find_protocol(m, proto_name);
    if (!p) return NULL;
    uint32_t pi = (uint32_t)(p - m->protocols);
    if (m->idx && m->idx->preq_ht) {
        uint32_t ri = rmod_preq_ht_head(m, pi, req_name);
        while (ri != RMOD_EMPTY_SLOT) {
            const RMod2ProtoReq *r = &m->proto_reqs[ri];
            bool is_stat = (r->flags & RMOD2_FLAG_STATIC) != 0;
            if (r->kind == kind && is_stat == want_static) return r;
            ri = m->idx->preq_next[ri];
        }
        return NULL;
    }
    uint32_t n = 0;
    const RMod2ProtoReq *reqs = rmod_proto_reqs(m, p, &n);
    for (uint32_t i = 0; i < n; i++) {
        bool is_stat = (reqs[i].flags & RMOD2_FLAG_STATIC) != 0;
        if (reqs[i].kind == kind && is_stat == want_static &&
            strcmp(rmod_str(m, reqs[i].name_off), req_name) == 0)
            return &reqs[i];
    }
    return NULL;
}

uint32_t rmod_find_proto_reqs(const RMod *m, const char *proto_name, const char *req_name,
                              const RMod2ProtoReq **out, uint32_t max_out) {
    if (!rmod_has_v2(m) || !proto_name || !req_name || !req_name[0]) return 0;
    const RMod2Protocol *p = rmod_find_protocol(m, proto_name);
    if (!p) return 0;
    uint32_t pi = (uint32_t)(p - m->protocols);
    uint32_t found = 0;
    if (m->idx && m->idx->preq_ht) {
        uint32_t ri = rmod_preq_ht_head(m, pi, req_name);
        while (ri != RMOD_EMPTY_SLOT) {
            if (out && found < max_out) out[found] = &m->proto_reqs[ri];
            found++;
            ri = m->idx->preq_next[ri];
        }
        return found;
    }
    uint32_t n = 0;
    const RMod2ProtoReq *reqs = rmod_proto_reqs(m, p, &n);
    for (uint32_t i = 0; i < n; i++) {
        if (strcmp(rmod_str(m, reqs[i].name_off), req_name) == 0) {
            if (out && found < max_out) out[found] = &reqs[i];
            found++;
        }
    }
    return found;
}

const RMod2WitnessTable *rmod_proto_witness_tables(const RMod *m, const RMod2Protocol *proto,
                                                   uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !proto || proto->wt_count == 0) return NULL;
    if (proto->wt_start > m->v2_hdr->nwitness_tables ||
        proto->wt_count > m->v2_hdr->nwitness_tables - proto->wt_start)
        return NULL;
    if (out_count) *out_count = proto->wt_count;
    return &m->witness_tables[proto->wt_start];
}

bool rmod_protocol_inherits(const RMod *m, const char *proto_name, const char *base_proto) {
    if (!rmod_has_v2(m) || !proto_name || !base_proto) return false;
    const RMod2Protocol *p = rmod_find_protocol(m, proto_name);
    if (!p) return false;
    return rmod_token_list_contains(rmod_str(m, p->inherited_off), base_proto, true);
}

bool rmod_protocol_has_assoc_type(const RMod *m, const char *proto_name, const char *assoc_name) {
    if (!rmod_has_v2(m) || !proto_name || !assoc_name || !assoc_name[0]) return false;
    const RMod2Protocol *p = rmod_find_protocol(m, proto_name);
    if (!p) return false;
    if (rmod_token_list_contains(rmod_str(m, p->associated_types_off), assoc_name, false))
        return true;
    return rmod_find_proto_req_kind(m, proto_name, assoc_name, RMOD2_MEMBER_ASSOC_TYPE, false) != NULL;
}

const RMod2VTableEntry *rmod_find_vtable_entry(const RMod *m, const char *class_name,
                                               const char *name, bool want_static) {
    if (!rmod_has_v2(m) || !class_name || !name || !name[0]) return NULL;
    const RMod2Class *c = rmod_find_class(m, class_name);
    if (!c) return NULL;
    uint32_t ci = (uint32_t)(c - m->classes);
    if (m->idx && m->idx->vt_ht) {
        uint64_t h = hash_idx_str(ci, name);
        uint32_t mask = m->idx->vt_ht_cap - 1u;
        uint32_t hi = (uint32_t)(h >> 32);
        uint32_t slot = (uint32_t)h & mask;
        for (;;) {
            const RModHtSlotU32 *s = &m->idx->vt_ht[slot];
            if (s->value == RMOD_EMPTY_SLOT) return NULL;
            if (s->hash_hi == hi && m->idx->vt_owner[s->value] == ci &&
                strcmp(rmod_str(m, m->vtable_entries[s->value].name_off), name) == 0) {
                uint32_t vi = s->value;
                while (vi != RMOD_EMPTY_SLOT) {
                    const RMod2VTableEntry *v = &m->vtable_entries[vi];
                    bool is_stat = (v->flags & RMOD2_FLAG_STATIC) != 0;
                    if (is_stat == want_static) return v;
                    vi = m->idx->vt_next[vi];
                }
                return NULL;
            }
            slot = (slot + 1u) & mask;
        }
    }
    if (c->vtable_start > m->v2_hdr->nvtable_entries ||
        c->vtable_count > m->v2_hdr->nvtable_entries - c->vtable_start)
        return NULL;
    for (uint32_t i = 0; i < c->vtable_count; i++) {
        const RMod2VTableEntry *v = &m->vtable_entries[c->vtable_start + i];
        bool is_stat = (v->flags & RMOD2_FLAG_STATIC) != 0;
        if (is_stat == want_static && strcmp(rmod_str(m, v->name_off), name) == 0) return v;
    }
    return NULL;
}

const RMod2Member *rmod_ext_members(const RMod *m, const RMod2Extension *ext, uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!rmod_has_v2(m) || !ext || ext->member_count == 0) return NULL;
    if (ext->member_start > m->v2_hdr->nmembers ||
        ext->member_count > m->v2_hdr->nmembers - ext->member_start)
        return NULL;
    if (out_count) *out_count = ext->member_count;
    return &m->members[ext->member_start];
}

const RMod2Member *rmod_find_ext_member(const RMod *m, const char *type_name,
                                        const char *member_name, bool want_static) {
    if (!rmod_has_v2(m) || !type_name || !member_name || !member_name[0]) return NULL;
    if (m->idx && m->idx->mem_ht) {
        uint32_t nid = rmod_mem_ht_head(m, type_name, member_name);
        while (nid != RMOD_EMPTY_SLOT) {
            const RModMemberNode *nd = &m->idx->mem_nodes[nid];
            if (nd->owner_kind == RMOD2_OWNER_EXTENSION) {
                const RMod2Member *mb = &m->members[nd->member_idx];
                bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
                if (is_stat == want_static &&
                    strcmp(rmod_mem_node_owner_name(m, nd), type_name) == 0 &&
                    strcmp(rmod_str(m, mb->name_off), member_name) == 0) {
                    return mb;
                }
            }
            nid = nd->next;
        }
        return NULL;
    }
    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        uint32_t mcnt = 0;
        const RMod2Member *ms = rmod_ext_members(m, &exts[i], &mcnt);
        for (uint32_t j = 0; j < mcnt; j++) {
            bool is_stat = (ms[j].flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static && strcmp(rmod_str(m, ms[j].name_off), member_name) == 0)
                return &ms[j];
        }
    }
    return NULL;
}

const RMod2Member *rmod_find_ext_method(const RMod *m, const char *type_name,
                                        const char *method_name, bool want_static) {
    if (!rmod_has_v2(m) || !type_name || !method_name || !method_name[0]) return NULL;
    if (m->idx && m->idx->mem_ht) {
        uint32_t nid = rmod_mem_ht_head(m, type_name, method_name);
        while (nid != RMOD_EMPTY_SLOT) {
            const RModMemberNode *nd = &m->idx->mem_nodes[nid];
            if (nd->owner_kind == RMOD2_OWNER_EXTENSION) {
                const RMod2Member *mb = &m->members[nd->member_idx];
                bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
                if (is_stat == want_static &&
                    (mb->kind == RMOD2_MEMBER_FUNC || mb->kind == RMOD2_MEMBER_INIT) &&
                    strcmp(rmod_mem_node_owner_name(m, nd), type_name) == 0 &&
                    strcmp(rmod_str(m, mb->name_off), method_name) == 0) {
                    return mb;
                }
            }
            nid = nd->next;
        }
        return NULL;
    }
    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        uint32_t mcnt = 0;
        const RMod2Member *ms = rmod_ext_members(m, &exts[i], &mcnt);
        for (uint32_t j = 0; j < mcnt; j++) {
            bool is_stat = (ms[j].flags & RMOD2_FLAG_STATIC) != 0;
            if (is_stat == want_static &&
                (ms[j].kind == RMOD2_MEMBER_FUNC || ms[j].kind == RMOD2_MEMBER_INIT) &&
                strcmp(rmod_str(m, ms[j].name_off), method_name) == 0)
                return &ms[j];
        }
    }
    return NULL;
}

const RMod2Member *rmod_find_ext_getter(const RMod *m, const char *type_name,
                                        const char *prop_name, bool want_static) {
    if (!rmod_has_v2(m) || !type_name || !prop_name || !prop_name[0]) return NULL;
    if (m->idx && m->idx->mem_ht) {
        uint32_t nid = rmod_mem_ht_head(m, type_name, prop_name);
        while (nid != RMOD_EMPTY_SLOT) {
            const RModMemberNode *nd = &m->idx->mem_nodes[nid];
            if (nd->owner_kind == RMOD2_OWNER_EXTENSION) {
                const RMod2Member *mb = &m->members[nd->member_idx];
                bool is_stat = (mb->flags & RMOD2_FLAG_STATIC) != 0;
                bool is_prop = (mb->kind == RMOD2_MEMBER_VAR || mb->kind == RMOD2_MEMBER_LET);
                bool has_get = (mb->flags & (RMOD2_FLAG_HAS_GETTER | RMOD2_FLAG_COMPUTED)) != 0 ||
                               mb->kind == RMOD2_MEMBER_LET || mb->kind == RMOD2_MEMBER_VAR;
                if (is_stat == want_static && is_prop && has_get &&
                    strcmp(rmod_mem_node_owner_name(m, nd), type_name) == 0 &&
                    strcmp(rmod_str(m, mb->name_off), prop_name) == 0) {
                    return mb;
                }
            }
            nid = nd->next;
        }
        return NULL;
    }
    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        uint32_t mcnt = 0;
        const RMod2Member *ms = rmod_ext_members(m, &exts[i], &mcnt);
        for (uint32_t j = 0; j < mcnt; j++) {
            bool is_stat = (ms[j].flags & RMOD2_FLAG_STATIC) != 0;
            bool is_prop = (ms[j].kind == RMOD2_MEMBER_VAR || ms[j].kind == RMOD2_MEMBER_LET);
            if (is_stat == want_static && is_prop &&
                strcmp(rmod_str(m, ms[j].name_off), prop_name) == 0)
                return &ms[j];
        }
    }
    return NULL;
}

uint32_t rmod_find_ext_members_all(const RMod *m, const char *type_name, const char *member_name,
                                   const RMod2Member **out, uint32_t max_out) {
    if (!rmod_has_v2(m) || !type_name || !member_name || !member_name[0]) return 0;
    uint32_t found = 0;
    if (m->idx && m->idx->mem_ht) {
        uint32_t nid = rmod_mem_ht_head(m, type_name, member_name);
        while (nid != RMOD_EMPTY_SLOT) {
            const RModMemberNode *nd = &m->idx->mem_nodes[nid];
            if (nd->owner_kind == RMOD2_OWNER_EXTENSION) {
                const RMod2Member *mb = &m->members[nd->member_idx];
                if (strcmp(rmod_mem_node_owner_name(m, nd), type_name) == 0 &&
                    strcmp(rmod_str(m, mb->name_off), member_name) == 0) {
                    if (out && found < max_out) out[found] = mb;
                    found++;
                }
            }
            nid = nd->next;
        }
        return found;
    }
    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        uint32_t mcnt = 0;
        const RMod2Member *ms = rmod_ext_members(m, &exts[i], &mcnt);
        for (uint32_t j = 0; j < mcnt; j++) {
            if (strcmp(rmod_str(m, ms[j].name_off), member_name) == 0) {
                if (out && found < max_out) out[found] = &ms[j];
                found++;
            }
        }
    }
    return found;
}

const RModParam *rmod_member_params(const RMod *m, const RMod2Member *mb, uint32_t *out_count) {
    if (!mb) { if (out_count) *out_count = 0; return NULL; }
    return ext_param_slice(m, mb->param_start, mb->param_count, out_count);
}

const RModParam *rmod_proto_req_params(const RMod *m, const RMod2ProtoReq *req, uint32_t *out_count) {
    if (!req) { if (out_count) *out_count = 0; return NULL; }
    return ext_param_slice(m, req->param_start, req->param_count, out_count);
}

const RModParam *rmod_vtable_params(const RMod *m, const RMod2VTableEntry *vt, uint32_t *out_count) {
    if (!vt) { if (out_count) *out_count = 0; return NULL; }
    return ext_param_slice(m, vt->param_start, vt->param_count, out_count);
}

bool rmod_ext_adds_conformance(const RMod *m, const char *type_name, const char *proto_name) {
    if (!rmod_has_v2(m) || !type_name || !proto_name || !proto_name[0]) return false;
    uint32_t ecnt = 0;
    const RMod2Extension *exts = rmod_find_extensions(m, type_name, &ecnt);
    for (uint32_t i = 0; i < ecnt; i++) {
        if (rmod_token_list_contains(rmod_str(m, exts[i].conformances_off), proto_name, true))
            return true;
    }
    return false;
}

bool rmod_type_conforms(const RMod *m, const char *type_name, const char *proto_name) {
    if (!m || !type_name || !proto_name || !proto_name[0]) return false;
    const RModDeclRef *ref = rmod_find_decl(m, type_name);
    if (ref) {
        if (ref->kind == RMOD_DECL_STRUCT && ref->index < m->hdr->nstructs &&
            rmod_token_list_contains(rmod_str(m, m->structs[ref->index].conformances_off), proto_name, true))
            return true;
        if (ref->kind == RMOD_DECL_ENUM && ref->index < m->hdr->nenums &&
            rmod_token_list_contains(rmod_str(m, m->enums[ref->index].conformances_off), proto_name, true))
            return true;
        if (rmod_has_v2(m) && ref->kind == RMOD_DECL_CLASS && ref->index < m->v2_hdr->nclasses &&
            rmod_token_list_contains(rmod_str(m, m->classes[ref->index].conformances_off), proto_name, true))
            return true;
        if (rmod_has_v2(m) && ref->kind == RMOD_DECL_PROTOCOL && ref->index < m->v2_hdr->nprotocols &&
            rmod_token_list_contains(rmod_str(m, m->protocols[ref->index].inherited_off), proto_name, true))
            return true;
    }
    if (rmod_find_witness_table(m, type_name, proto_name) != NULL) return true;
    return rmod_ext_adds_conformance(m, type_name, proto_name);
}

/* ---------- Dump ---------- */

static void dump_generics(const RMod *m, FILE *out, uint32_t start, uint32_t count) {
    if (count == 0 || !rmod_has_v2(m)) return;
    fprintf(out, "<");
    for (uint32_t i = 0; i < count; i++) {
        const RMod2GenericParam *g = &m->generic_params[start + i];
        if (i) fprintf(out, ", ");
        if (g->flags & RMOD2_GPARAM_VARIADIC) fprintf(out, "each ");
        fprintf(out, "%s", rmod_str(m, g->name_off));
        if (g->constraints_off)
            fprintf(out, ": %s", rmod_str(m, g->constraints_off));
    }
    fprintf(out, ">");
}

void rmod_dump(const RMod *m, FILE *out) {
    if (!m || !out) return;
    const RModHeader *h = m->hdr;
    fprintf(out, "%s module=%s platform=%s minos=%s content_hash=0x%016" PRIx64 "\n",
            rmod_has_v2(m) ? RMOD2_MAGIC : RMOD_MAGIC,
            rmod_str(m, h->mod_name_off),
            rmod_str(m, h->platform_off),
            rmod_str(m, h->minos_off),
            h->content_hash);
    fprintf(out, "  imports (%u):", h->nimports);
    for (uint32_t i = 0; i < h->nimports; i++) {
        fprintf(out, " %s", rmod_str(m, m->imports[i]));
    }
    fprintf(out, "\n");
    for (uint32_t i = 0; i < h->nstructs; i++) {
        const RModStruct *s = &m->structs[i];
        const RMod2StructMeta *sm = rmod_struct_meta(m, i);
        fprintf(out, "  struct %s", rmod_str(m, s->name_off));
        if (sm) dump_generics(m, out, sm->generic_start, sm->generic_count);
        fprintf(out, " (size=%u align=%u stride=%u xi=%u) : %s",
                s->size, s->align, s->stride,
                s->extra_inhabitants, rmod_str(m, s->conformances_off));
        if (sm) fprintf(out, " [swift_flags=0x%x]", sm->swift_flags);
        fprintf(out, "\n");
        fprintf(out, "    nominal=%s metadata=%s vwt=%s\n",
                rmod_str(m, s->nominal_sym_off),
                rmod_str(m, s->metadata_sym_off),
                rmod_str(m, s->vwt_sym_off));
        for (uint32_t j = 0; j < s->field_count; j++) {
            const RModField *f = &m->fields[s->field_start + j];
            fprintf(out, "    %s %s: %s @+%u (size=%u align=%u)\n",
                    f->is_let ? "let" : "var",
                    rmod_str(m, f->name_off),
                    rmod_str(m, f->type_off),
                    f->byte_offset, f->size, f->align);
        }
        if (sm && sm->view_prop_count > 0) {
            for (uint32_t j = 0; j < sm->view_prop_count; j++) {
                const RMod2ViewProp *vp = &m->view_props[sm->view_prop_start + j];
                fprintf(out, "    [view_prop wrap=%u:%s] %s %s: %s @+%u (size=%u align=%u)\n",
                        vp->wrapper_kind, rmod_str(m, vp->wrapper_name_off),
                        vp->is_let ? "let" : "var",
                        rmod_str(m, vp->name_off),
                        rmod_str(m, vp->type_off),
                        vp->byte_offset, vp->size, vp->align);
            }
        }
    }
    for (uint32_t i = 0; i < h->nenums; i++) {
        const RModEnum *e = &m->enums[i];
        fprintf(out, "  enum %s", rmod_str(m, e->name_off));
        if (e->raw_type_off) fprintf(out, " : %s", rmod_str(m, e->raw_type_off));
        fprintf(out, " (size=%u align=%u stride=%u xi=%u tag_kind=%u tag_off=%u tag_size=%u payload=%u empty=%u) conformances=[%s]\n",
                e->size, e->align, e->stride, e->extra_inhabitants,
                e->tag_kind, e->tag_byte_offset, e->tag_size,
                e->num_payload_cases, e->num_empty_cases,
                rmod_str(m, e->conformances_off));
        fprintf(out, "    nominal=%s metadata=%s vwt=%s\n",
                rmod_str(m, e->nominal_sym_off),
                rmod_str(m, e->metadata_sym_off),
                rmod_str(m, e->vwt_sym_off));
        for (uint32_t j = 0; j < e->case_count; j++) {
            const RModEnumCase *c = &m->enum_cases[e->case_start + j];
            fprintf(out, "    case %s", rmod_str(m, c->name_off));
            if (c->has_payload)
                fprintf(out, "(%s) [payload_size=%u]", rmod_str(m, c->payload_type_off), c->payload_size);
            if (c->raw_value_off)
                fprintf(out, " = %s", rmod_str(m, c->raw_value_off));
            fprintf(out, " [tag=%u]\n", c->tag);
        }
    }
    for (uint32_t i = 0; i < h->nfuncs; i++) {
        const RModFunc *f = &m->funcs[i];
        const RMod2FuncMeta *fm = rmod_func_meta(m, i);
        fprintf(out, "  func %s", rmod_str(m, f->name_off));
        if (fm) dump_generics(m, out, fm->generic_start, fm->generic_count);
        fprintf(out, "(");
        for (uint32_t j = 0; j < f->param_count; j++) {
            const RModParam *p = &m->params[f->param_start + j];
            if (j) fprintf(out, ", ");
            fprintf(out, "%s %s: %s", rmod_str(m, p->label_off),
                    rmod_str(m, p->name_off), rmod_str(m, p->type_off));
        }
        fprintf(out, ") -> %s [sym=%s flags=0x%x",
                rmod_str(m, f->return_type_off),
                rmod_str(m, f->mangled_sym_off),
                f->flags);
        if (fm) fprintf(out, " swift_flags=0x%x", fm->swift_flags);
        fprintf(out, "]\n");
    }
    for (uint32_t i = 0; i < h->nconsts; i++) {
        const RModConst *c = &m->consts[i];
        if (c->flags & RMOD_CONST_FLAG_TYPEALIAS) {
            fprintf(out, "  typealias %s = %s\n",
                    rmod_str(m, c->name_off),
                    rmod_str(m, c->type_off));
        } else {
            fprintf(out, "  const %s: %s = %s [sym=%s]\n",
                    rmod_str(m, c->name_off),
                    rmod_str(m, c->type_off),
                    rmod_str(m, c->value_off),
                    rmod_str(m, c->mangled_sym_off));
        }
    }

    if (!rmod_has_v2(m)) return;

    const RMod2ExtHeader *v2 = m->v2_hdr;
    fprintf(out, "  [RMX2] protocols=%u reqs=%u wt=%u classes=%u vtable=%u extensions=%u members=%u view_props=%u generics=%u\n",
            v2->nprotocols, v2->nproto_reqs, v2->nwitness_tables,
            v2->nclasses, v2->nvtable_entries, v2->nextensions,
            v2->nmembers, v2->nview_props, v2->ngeneric_params);

    for (uint32_t i = 0; i < v2->nprotocols; i++) {
        const RMod2Protocol *p = &m->protocols[i];
        fprintf(out, "  protocol %s", rmod_str(m, p->name_off));
        dump_generics(m, out, p->generic_start, p->generic_count);
        if (p->inherited_off) fprintf(out, " : %s", rmod_str(m, p->inherited_off));
        fprintf(out, " [desc=%s flags=0x%x]\n",
                rmod_str(m, p->descriptor_sym_off), p->flags);
        for (uint32_t j = 0; j < p->req_count; j++) {
            const RMod2ProtoReq *r = &m->proto_reqs[p->req_start + j];
            fprintf(out, "    req[%u] %s: %s [sym=%s flags=0x%x]\n",
                    r->kind, rmod_str(m, r->name_off), rmod_str(m, r->signature_off),
                    rmod_str(m, r->req_sym_off), r->flags);
        }
        for (uint32_t j = 0; j < p->wt_count; j++) {
            const RMod2WitnessTable *wt = &m->witness_tables[p->wt_start + j];
            fprintf(out, "    wt %s : %s [sym=%s]\n",
                    rmod_str(m, wt->conforming_type_off),
                    rmod_str(m, wt->protocol_name_off),
                    rmod_str(m, wt->symbol_off));
        }
    }

    for (uint32_t i = 0; i < v2->nclasses; i++) {
        const RMod2Class *c = &m->classes[i];
        fprintf(out, "  class %s", rmod_str(m, c->name_off));
        dump_generics(m, out, c->generic_start, c->generic_count);
        if (c->superclass_off) fprintf(out, " : %s", rmod_str(m, c->superclass_off));
        if (c->conformances_off) fprintf(out, " (%s)", rmod_str(m, c->conformances_off));
        fprintf(out, " [nominal=%s meta=%s flags=0x%x]\n",
                rmod_str(m, c->nominal_sym_off),
                rmod_str(m, c->metadata_sym_off),
                c->flags);
        for (uint32_t j = 0; j < c->vtable_count; j++) {
            const RMod2VTableEntry *v = &m->vtable_entries[c->vtable_start + j];
            fprintf(out, "    vtable[%u] %s: %s [sym=%s flags=0x%x]\n",
                    v->slot_index, rmod_str(m, v->name_off),
                    rmod_str(m, v->signature_off),
                    rmod_str(m, v->mangled_sym_off), v->flags);
        }
    }

    for (uint32_t i = 0; i < v2->nextensions; i++) {
        const RMod2Extension *e = &m->extensions[i];
        fprintf(out, "  extension %s", rmod_str(m, e->extended_type_off));
        dump_generics(m, out, e->generic_start, e->generic_count);
        if (e->conformances_off) fprintf(out, " : %s", rmod_str(m, e->conformances_off));
        if (e->where_clause_off) fprintf(out, " where %s", rmod_str(m, e->where_clause_off));
        fprintf(out, " (%u members)\n", e->member_count);
        for (uint32_t j = 0; j < e->member_count; j++) {
            const RMod2Member *mb = &m->members[e->member_start + j];
            fprintf(out, "    member[%u] %s: %s [sym=%s flags=0x%x]\n",
                    mb->kind, rmod_str(m, mb->name_off),
                    rmod_str(m, mb->signature_off),
                    rmod_str(m, mb->mangled_sym_off), mb->flags);
        }
    }
}
