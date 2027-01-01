/*
 * rec_protocol.c: the descriptor of a protocol of this file, and what a protocol consists of for the writers in
 * compiler/conf_*.c.
 */
#include "rec_conf.h"

#include "em_internal.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- Shared with rec_conf.c ---- */

bool rec_conf_refuse(EmModule *em, OneWhy why, SrcLoc loc, const char *fmt, ...) {
    OneText text = {.arena = em->cx->arena};
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *said = ONE_NEW_N(em->cx->arena, char, (size_t)(n < 0 ? 0 : n) + 1u);
    va_start(ap, fmt);
    if (n >= 0) vsnprintf(said, (size_t)n + 1u, fmt, ap);
    va_end(ap);
    one_text(&text, "%s", said);
    /* the next record starts without the error of this one */
    if (em->rt && em->rt->error) one_text(&text, ": %s", em->rt->error);
    if (em->rt) em->rt->error = NULL;
    return one_refuse(em->cx, ONE_DATA, why, ONE_CAP_PROTOCOLS, loc, "%s", text.items);
}

bool rec_has_table(OneCx *cx, const Dcl *proto) {
    return !(proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) && !dcl_foreign(cx, proto);
}

static uint32_t code_end(EmModule *em) {
    const MeSec *text = me_section(em->me, em->cg->secs.text);
    return text ? (uint32_t)text->len : 0u;
}

typedef struct Start { uint32_t at; const char *name; } Start;

static int by_place(const void *a, const void *b) {
    const Start *x = a, *y = b;
    return (x->at > y->at) - (x->at < y->at);
}

/* The writers define a symbol where a function starts and leave no gaps. */
static bool tell_code(EmModule *em, uint32_t start, SrcLoc loc) {
    const uint32_t end = code_end(em);
    const int section = em->cg->secs.text;
    ONE_VEC(Start) starts = {0};
    if (start == end) return true;
    const size_t first = em->rec_def_mark <= em->me->ntracked_defs ? em->rec_def_mark : 0;
    for (size_t k = first; k < em->me->ntracked_defs; k++) {
        const MeSym *s = &em->me->syms[em->me->tracked_defs[k]];
        if (s->sec_idx == section && !s->is_alt_entry && s->sec_off >= start)
            *ONE_PUSH(em->cx->arena, &starts) = (Start){(uint32_t)s->sec_off, s->name};
    }
    if (starts.count > 1) qsort(starts.items, starts.count, sizeof(Start), by_place);
    if (!starts.count || starts.items[0].at != start)
        return rec_conf_refuse(em, ONE_WHY_BUG, loc, "code without a name was written for a record");
    for (uint32_t i = 0; i < starts.count; i++) {
        const uint32_t next = i + 1u < starts.count ? starts.items[i + 1u].at : end;
        if (!em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = section, .start = starts.items[i].at, .end = next,
                                    .symbol = starts.items[i].name})) return false;
    }
    return true;
}

bool rec_begin(EmModule *em, const RqItem *item, uint32_t *start) {
    if (!em->rt) return rec_conf_refuse(em, ONE_WHY_BUG, item->loc, "records without a module");
    if (!me_ok(em->me))
        return rec_conf_refuse(em, ONE_WHY_UNKNOWN, item->loc, "not tried, since the object is spoilt already");
    *start = code_end(em);
    em->rec_def_mark = (uint32_t)em->me->ntracked_defs;
    return true;
}

bool rec_finish(EmModule *em, bool ok, uint32_t start, const RqItem *item) {
    if (!ok || em->rt->error)
        return rec_conf_refuse(em, ONE_WHY_UNKNOWN, item->loc, "the record '%s' cannot be written", item->symbol);
    if (!me_ok(em->me))
        return rec_conf_refuse(em, ONE_WHY_BUG, item->loc, "the record '%s' cannot be written: %s", item->symbol, me_error(em->me));
    return tell_code(em, start, item->loc);
}

/* ---- What a protocol consists of ---- */

static bool method_kind(const Dcl *f, RtMethodKind *out) {
    static const uint8_t kAccessors[DCL_ACC_COUNT] = {
        [DCL_GET] = RT_M_GETTER + 1, [DCL_SET] = RT_M_SETTER + 1, [DCL_MODIFY] = RT_M_MODIFY + 1, [DCL_READ] = RT_M_READ + 1};
    if (f->kind == DCL_FUNC) *out = RT_M_METHOD;
    else if (f->kind == DCL_INIT) *out = RT_M_INIT;
    else if (f->kind == DCL_ACCESSOR && kAccessors[f->acc]) *out = (RtMethodKind)(kAccessors[f->acc] - 1);
    else return false;
    return true;
}

/* Tables and descriptors need of a member what kind it is, and its symbol where the protocol is one that may grow. */
static bool describe_member(EmModule *em, const RtDecl *proto, const DclReq *req, ConfRequirement *out) {
    OneCx *cx = em->cx;
    const Dcl *f = req->decl, *whole = f->kind == DCL_ACCESSOR ? f->parent : f;
    RtDecl *member = ONE_NEW(cx->arena, RtDecl);
    RtType *type = ONE_NEW(cx->arena, RtType);
    if (!method_kind(f, &out->kind)) return false;
    member->kind = whole->kind == DCL_VAR ? RT_DECL_VAR : whole->kind == DCL_SUBSCRIPT ? RT_DECL_SUBSCRIPT : RT_DECL_FUNC;
    member->name = one_printf(cx->arena, "%.*s", (int)whole->name.len, whole->name.ptr);
    member->parent = proto;
    member->is_static = (whole->flags & DCL_F_STATIC) != 0;
    out->member = member;
    if (f->kind == DCL_ACCESSOR) {
        out->async = (f->flags & DCL_F_ASYNC) != 0;
    } else {
        type->kind = RT_TY_FUNC;
        type->async = (f->flags & DCL_F_ASYNC) != 0;
        member->type = type;
    }
    if (proto->resilient || (cx->options->evolution && dcl_module_of(whole) == dcl_this_module(cx))) {
        const char *symbol = sym_requirement(cx, whole->parent, req);
        if (!symbol) return false;
        out->descriptor = one_printf(cx->arena, "_%s", symbol);
    }
    return true;
}

/* Two lists say what a witness table has: the one that calls go by, and the one that records are written from. */
static bool same_entries(EmModule *em, const Dcl *proto, const RecProtocol *p) {
    static const uint8_t kKinds[] = {[CONF_E_BASE] = DCL_REQ_BASE, [CONF_E_ASSOC_TYPE] = DCL_REQ_ASSOC_TYPE,
                                     [CONF_E_ASSOC_CONFORMANCE] = DCL_REQ_ASSOC_CONF, [CONF_E_MEMBER] = DCL_REQ_FUNC};
    size_t count;
    const ConfEntry *list = conf_entries(em->rt, &p->is, &count);
    if (!list || count != p->entry_count) return false;
    for (size_t i = 0; i < count; i++) {
        const DclReq *want = &p->entries[i];
        if (kKinds[list[i].kind] != want->kind) return false;
        switch (list[i].kind) {
        case CONF_E_MEMBER:
            if (p->members[list[i].index] != want) return false;
            break;
        case CONF_E_ASSOC_TYPE:
            if (p->assocs[list[i].index] != want) return false;
            break;
        case CONF_E_BASE:
        case CONF_E_ASSOC_CONFORMANCE:
            if (p->sig->reqs[list[i].index].proto != want->proto || p->sig->reqs[list[i].index].subject != want->subject)
                return false;
            break;
        }
        if (!list[i].descriptor) continue;
        const char *symbol = sym_requirement(em->cx, proto, want);
        if (!symbol || strcmp(list[i].descriptor + 1, symbol) != 0) return false;
    }
    return true;
}

/* Members can be added to a public protocol. Older conformances get the defaults from the
 * descriptor and clients use the dispatch entry instead of a constant witness table offset. */
static bool evolving_member(EmModule *em, const DclReq *req, bool exported, ConfRequirement *member) {
    OneCx *cx = em->cx;
    const Dcl *d = req->decl;
    if (!exported || !req->has_default) return true;
    const char *name = rq_witness_thunk(cx, NULL, d, d->loc);
    if (name && (d->flags & DCL_F_ASYNC)) name = sym_async_pointer(cx, name);
    if (!name) return false;
    member->resilient_default = one_printf(cx->arena, "_%s", name);
    return true;
}

static RecProtocol *describe_protocol(EmModule *em, const Dcl *proto, SrcLoc loc, bool evolves) {
    OneCx *cx = em->cx;
    const char *name = dcl_full_name(cx, proto);
    RecProtocol *p = ONE_NEW(cx->arena, RecProtocol);
    const RtDecl *decl = sym_rt_decl(cx, proto);
    p->sig = decl ? dcl_req_sig(cx, proto) : NULL;
    const RtGenericSig *sig = p->sig ? sym_rt_sig(cx, p->sig, NULL, 0) : NULL;
    if (!sig) {
        rec_conf_refuse(em, ONE_WHY_UNKNOWN, loc, "protocol '%s': %s", name, sym_rt_why(cx));
        return NULL;
    }
    if (sig->nreqs != p->sig->req_count || !dcl_requirements(cx, proto, &p->entries, &p->entry_count)) {
        rec_conf_refuse(em, ONE_WHY_UNKNOWN, loc, "the requirements of protocol '%s' are not known", name);
        return NULL;
    }
    ConfRequirement *members = ONE_NEW_N(cx->arena, ConfRequirement, p->entry_count + 1u);
    ConfAssociated *assocs = ONE_NEW_N(cx->arena, ConfAssociated, p->entry_count + 1u);
    p->members = ONE_NEW_N(cx->arena, const DclReq *, p->entry_count + 1u);
    p->assocs = ONE_NEW_N(cx->arena, const DclReq *, p->entry_count + 1u);
    const bool exported = evolves && !dcl_promises_layout(proto);
    p->is = (ConfProtocol){.decl = decl, .evolves = evolves, .reqs = sig->reqs, .nreqs = sig->nreqs, .assocs = assocs, .members = members};
    for (uint32_t i = 0; i < p->entry_count; i++) {
        const DclReq *r = &p->entries[i];
        if (r->kind == DCL_REQ_ASSOC_TYPE) {
            p->assocs[p->is.nassocs] = r;
            ConfAssociated *assoc = &assocs[p->is.nassocs++];
            assoc->name = one_printf(cx->arena, "%.*s", (int)r->decl->name.len, r->decl->name.ptr);
            if (exported && r->has_default) {
                const Ty *type = dcl_resolve(cx, r->decl->ast->as.alias_decl.aliased_type, proto);
                const GenSig *self;
                if (!ty_known(type) || !dcl_sig(cx, proto, &self) || !(assoc->default_type = sym_rt_type(cx, type, self, NULL, 0))) {
                    rec_conf_refuse(em, ONE_WHY_UNKNOWN, loc, "default type of '%s' in protocol '%s' is not known", assoc->name, name);
                    return NULL;
                }
            }
        } else if (r->kind == DCL_REQ_FUNC) {
            ConfRequirement *member = &members[p->is.nmembers];
            if (!describe_member(em, decl, r, member) || (evolves && !evolving_member(em, r, exported, member))) {
                rec_conf_refuse(em, ONE_WHY_UNKNOWN, loc, "a requirement of protocol '%s' has no record", name);
                return NULL;
            }
            p->members[p->is.nmembers++] = r;
        }
    }
    if (!same_entries(em, proto, p)) {
        rec_conf_refuse(em, ONE_WHY_BUG, loc, "two lists of the entries of protocol '%s' differ", name);
        return NULL;
    }
    return p;
}

const RecProtocol *rec_protocol(EmModule *em, const Dcl *proto, SrcLoc loc) {
    return describe_protocol(em, proto, loc, false);
}

/* ---- Code for the descriptor ---- */

typedef struct ProtocolCode {
    EmModule *em;
    const Dcl *proto;
    const RecProtocol *description;
} ProtocolCode;

static bool dispatch(void *with, size_t member) {
    ProtocolCode *code = with;
    const Dcl *d = code->description->members[member]->decl;
    return rq_dispatch_thunk(code->em->cx, d, d->kind == DCL_INIT, d->loc) != NULL;
}

static bool default_table(void *with, const char *symbol, size_t requirement) {
    ProtocolCode *code = with;
    OneCx *cx = code->em->cx;
    const GenReq *req = &code->description->sig->reqs[requirement];
    if (req->kind != GEN_CONFORMS || !ty_is(req->subject, TY_ASSOC) || !req->subject->as.assoc.assoc)
        return rec_conf_refuse(code->em, ONE_WHY_BUG, code->proto->loc, "a default table without an associated type");
    const Dcl *assoc = req->subject->as.assoc.assoc;
    const GenSig *sig;
    const Conf *table;
    const Ty *type = assoc->ast ? dcl_resolve(cx, assoc->ast->as.alias_decl.aliased_type, code->proto) : NULL;
    if (!ty_known(type) || !dcl_sig(cx, code->proto, &sig) || ty_conforms(cx, type, req->proto, sig, &table) != TY_YES || !table)
        return rec_conf_refuse(code->em, ONE_WHY_UNKNOWN, assoc->loc, "default conformance of '%s' is not known", dcl_full_name(cx, assoc));
    return rec_default_table(code->em, assoc->loc, symbol, code->proto, sig, table);
}

/* ---- The maker ---- */

bool em_write_protocol(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    uint32_t start;
    if (!rec_begin(em, item, &start)) return false;
    RecProtocol *p = describe_protocol(em, item->key.decl, item->loc, cx->options->evolution);
    if (!p) return false;
    if (p->sig->param_count)
        p->is.inverse = (p->sig->params[0].not_copyable ? 1u : 0u) | (p->sig->params[0].not_escapable ? 2u : 0u);
    ProtocolCode context = {em, item->key.decl, p};
    const ConfProtocolCode code = {.with = &context, .dispatch = dispatch, .accessor = default_table};
    return rec_finish(em, conf_emit_protocol_using(em->rt, &p->is, &code), start, item);
}
