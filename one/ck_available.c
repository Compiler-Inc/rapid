/* ck_available.c: uses of what the oldest system that the module runs on does not have, and of what nobody may use. */
#include "ck.h"
#include "dcl_in.h"
#include "desugar.h"

#include <string.h>

/* ---- Code that only newer systems reach ---- */

/* The furthest place in some statements. */
typedef struct Reach { uint32_t to; } Reach;

static void reach(Reach *r, SrcLoc loc) {
    if (loc.line && loc.offset > r->to) r->to = loc.offset;
}

static DsWalk reach_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    const AstExpr *e = *slot;
    (void)scope;
    reach(ctx, e->loc);
    if (e->kind == EXPR_MEMBER) reach(ctx, e->as.member.member.loc);
    return DS_GO;
}

static DsWalk reach_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    reach(ctx, (*slot)->loc);
    if ((*slot)->kind == TYPE_NAMED) reach(ctx, (*slot)->as.named.name.loc);
    return DS_GO;
}

static DsWalk reach_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    reach(ctx, (*slot)->loc);
    return DS_GO;
}

static DsWalk reach_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    reach(ctx, (*slot)->loc);
    return DS_GO;
}

static uint32_t end_of(AstStmt *const *body, uint32_t count) {
    Reach r = {0};
    const DsVisitor v = {.ctx = &r, .decl = reach_decl, .stmt = reach_stmt, .expr = reach_expr, .type = reach_type};
    for (uint32_t i = 0; i < count; i++) {
        AstStmt *s = body[i];
        if (s) (void)ds_walk_stmt(&v, &s, NULL);
    }
    return r.to;
}

static void add(OneCx *cx, uint32_t from, uint32_t to, uint32_t version) {
    OneModule *m = cx->module;
    if (cx->file == ONE_NO_FILE || to < from || version <= cx->options->min_os) return;
    *ONE_PUSH(m->arena, &m->files[cx->file].reached) = (OneReached){from, to, version};
}

/* `#unavailable`: what follows is for the older ones. */
static bool is_negative(const AstCondition *c) { return c->loc.len == strlen("#unavailable"); }

/* The conditions behind it count as well. */
static void add_body(OneCx *cx, const AstCondition *conds, uint32_t count, AstStmt *const *body, uint32_t body_count) {
    for (uint32_t i = 0; i < count; i++) {
        if (conds[i].kind != COND_AVAILABILITY || is_negative(&conds[i])) continue;
        Reach r = {end_of(body, body_count)};
        const DsVisitor v = {.ctx = &r, .decl = reach_decl, .stmt = reach_stmt, .expr = reach_expr, .type = reach_type};
        for (uint32_t k = i + 1; k < count; k++) {
            AstExpr *e = conds[k].expr;
            if (e) (void)ds_walk_expr(&v, &e, NULL);
        }
        add(cx, conds[i].loc.offset, r.to, dcl_version_in(cx, conds[i].avail_text));
    }
}

void ck_note_reached(OneCx *cx, AstStmt *const *block, uint32_t at, uint32_t count) {
    const AstStmt *s = block[at];
    if (s->kind == STMT_WHILE) {
        add_body(cx, s->as.while_stmt.conds, s->as.while_stmt.cond_count, s->as.while_stmt.body, s->as.while_stmt.body_count);
        return;
    }
    const AstCondition *conds = s->as.if_stmt.conds;
    const uint32_t cond_count = s->as.if_stmt.cond_count;
    if (s->kind == STMT_GUARD) {
        add_body(cx, conds, cond_count, block + at + 1, count - at - 1);
    } else if (s->kind == STMT_IF) {
        add_body(cx, conds, cond_count, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
    } else {
        return;
    }
    /* The newest of several counts for the branches behind it, whatever else is asked. */
    uint32_t version = 0;
    for (uint32_t i = 0; i < cond_count; i++) {
        const uint32_t v = conds[i].kind == COND_AVAILABILITY && is_negative(&conds[i]) ? dcl_version_in(cx, conds[i].avail_text) : 0;
        if (v > version) version = v;
    }
    AstStmt *const *other = s->as.if_stmt.else_if ? &s->as.if_stmt.else_if : s->as.if_stmt.else_body;
    const uint32_t other_count = s->as.if_stmt.else_if ? 1 : s->as.if_stmt.else_count;
    if (version && other_count) add(cx, other[0]->loc.offset, end_of(other, other_count), version);
}

/* ---- Uses ---- */

static bool in_module(const Dcl *d) { return d->file != UINT32_MAX && !dcl_from_image(d); }

/* With all that is around it. */
static uint32_t needed(OneCx *cx, const Dcl *d) {
    uint32_t version = 0;
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        const uint32_t own = in_module(d) ? dcl_written_system(cx, d) : dcl_introduced(cx, d);
        if (own > version) version = own;
    }
    return version;
}

static bool is_gone(const OneCx *cx, const Dcl *d) {
    for (; d && d->kind != DCL_MODULE; d = d->parent)
        if (dcl_says_unavailable(cx, d)) return true;
    return false;
}

/* A derived member names every case. The one who wrote the type gets no error for that. */
static bool nobody_wrote(const Dcl *d) {
    for (; d && d->kind != DCL_MODULE && !dcl_is_type(d) && d->kind != DCL_EXTENSION; d = d->parent)
        if (d->flags & DCL_F_IMPLICIT) return true;
    return false;
}

bool ck_is_newer(OneCx *cx, const Dcl *d, const Dcl *than) {
    const uint32_t own = in_module(d) ? dcl_written_system(cx, d) : 0;
    return own > cx->options->min_os && own > needed(cx, than);
}

/* Macro-generated functions are added after ck_local_names ran, so leading `guard #available(...)` conditions are checked here. */
static bool guarded_in_expansion(OneCx *cx, const Dcl *from, uint32_t version) {
    const StrView src = cx->module->files[cx->file].text;
    for (const Dcl *cur = from; cur && cur->kind != DCL_MODULE && !dcl_is_type(cur) && cur->kind != DCL_EXTENSION;
         cur = cur->parent) {
        const AstDecl *a = cur->ast;
        if (!a || a->kind != DECL_FUNC) continue;
        const bool in_source = a->text.ptr && src.ptr && a->text.ptr >= src.ptr && a->text.ptr < src.ptr + src.len;
        if (in_source) continue;
        for (uint32_t i = 0; i < a->as.func_decl.body_count; i++) {
            const AstStmt *s = a->as.func_decl.body[i];
            if (!s || s->kind != STMT_GUARD) break;
            for (uint32_t k = 0; k < s->as.if_stmt.cond_count; k++) {
                const AstCondition *c = &s->as.if_stmt.conds[k];
                if (c->kind != COND_AVAILABILITY || is_negative(c)) continue;
                if (dcl_version_in(cx, c->avail_text) >= version) return true;
            }
        }
    }
    return false;
}

bool ck_check_available(OneCx *cx, const Dcl *d, const Dcl *from, SrcLoc loc) {
    if (!d) return true;
    const Dcl *orig = d;
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || !loc.line || cx->file == ONE_NO_FILE || (from->file != cx->file && from->kind != DCL_MODULE)) return true;
    const OneFile *f = &cx->module->files[cx->file];
    if (loc.offset >= f->text.len || (in_module(d) && dcl_rec(d)->local) || d->kind == DCL_PARAM) return true;
    /* What nobody may use may name such types, and what is in them, but call nothing that is marked itself. */
    const bool marked = (dcl_says_unavailable(cx, orig) || dcl_says_unavailable(cx, d)) &&
                        !dcl_is_type(d) && d->kind != DCL_PROTOCOL && d->kind != DCL_TYPEALIAS;
    if (in_module(d) && is_gone(cx, orig) && !nobody_wrote(from) && (marked || !is_gone(cx, from)))
        return ck_error(cx, loc, "availability_decl_unavailable", "'%s' is unavailable", ck_name(cx, d));
    if (is_gone(cx, from) || nobody_wrote(from)) return true;
    uint32_t version = needed(cx, orig);
    /* A read-only property whose getter requires a newer OS needs that OS on every use; if both get and set are
     * newer, every use needs at least the older of the two. */
    if (orig->kind == DCL_VAR && in_module(orig)) {
        const Dcl *get = dcl_accessor(cx, orig, DCL_GET), *set = dcl_accessor(cx, orig, DCL_SET);
        const uint32_t gv = get ? needed(cx, get) : 0, sv = set ? needed(cx, set) : 0;
        const uint32_t acc_v = !set ? gv : (gv < sv ? gv : sv);
        if (acc_v > version) version = acc_v;
    }
    if (version <= cx->options->min_os || version <= needed(cx, from)) return true;
    for (uint32_t i = 0; i < f->reached.count; i++) {
        const OneReached *r = &f->reached.items[i];
        if (loc.offset >= r->from && loc.offset <= r->to && r->version >= version) return true;
    }
    if (guarded_in_expansion(cx, from, version)) return true;
    const uint32_t major = version >> 16, minor = version >> 8 & 0xff, patch = version & 0xff;
    const char *text = patch ? one_printf(cx->arena, "%u.%u.%u", major, minor, patch) : minor ? one_printf(cx->arena, "%u.%u", major, minor)
                       : one_printf(cx->arena, "%u", major);
    return ck_error(cx, loc, "availability_decl_only_in", "'%s' is only available in %s %s or newer", ck_name(cx, d), dcl_system_name(cx), text);
}
