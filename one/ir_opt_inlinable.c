/*
 * ir_opt_inlinable.c: lazy @inlinable / @_transparent SDK body loader.
 *
 * Runs right after initial request lowering and before canonicalization /
 * optimization (under -O and -Osize only). Scans live call sites for
 * DCL_EXTERNAL SDK declarations that carry DCL_F_INLINABLE or DCL_F_TRANSPARENT
 * and have a body stored in the SDK image (sdk_ast_with_body).
 *
 * Materialization is strictly speculative, isolated, and non-fatal:
 *   - Lowers each candidate into a fresh temporary IrModule (tmp_m) with a
 *     fresh temporary Rq queue (tmp_rq), so failed or pruned bodies NEVER
 *     mutate m->funcs, m->names, m->globals, m->keypaths, or cx->requests.
 *   - Runs tq_check_body -> tt_build_body -> tt_verify_body -> lw_body/lw_init
 *     -> ir_verify_func -> ir_escape_pass -> ir_access_pass -> ir_init_pass ->
 *     ir_verify_func -> ir_region_pass -> lw_open_destroys.
 *   - Checks the complete group of local helpers, their signatures and
 *     external references before publishing any body in the caller's module.
 *     Helper bodies are emitted only when reachable after optimization.
 *   - Keeps generic dispatch available through concrete specialization.
 *   - After optimization finishes, ir_opt_inlinable_strip restores every
 *     materialized external function back to an empty declaration with its
 *     original IR_EXTERNAL / IR_EXTERNAL_WEAK linkage.
 */
#include "ir_opt_inlinable.h"
#include "ir_opt_ipo.h"
#include "ir_opt_spec.h"
#include "ir_specialize.h"
#include "dcl_image.h"
#include "gate_expected.h"
#include "ir_region.h"
#include "lw.h"
#include "tq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool lw_open_destroys(IrModule *m, IrFunc *f);               /* lw_ownership.c */

enum {
    INL_MAX_DEPTH = 5u,
    INL_MAX_DEPTH_MODULE = 8u,
    INL_MAX_BODIES_O = 96u,
    INL_MAX_BODIES_OS = 24u,
    INL_MAX_ATTEMPTS_O = 256u,
    INL_MAX_ATTEMPTS_OS = 64u,
    INL_MAX_BLOCKS = 12u,
    INL_MAX_INSTS = 128u,
};

enum {
    MEMO_UNSEEN = 0,
    MEMO_QUEUED = 1,
    MEMO_FAILED = 2,
    MEMO_LOADED = 3,
};

typedef struct WorkItem {
    IrFunc *f;
    uint32_t depth;
} WorkItem;

typedef struct InlStats {
    bool enabled;
    uint32_t candidates;
    uint32_t loaded;
    uint32_t pruned;
    uint32_t fail_tq;
    uint32_t fail_tt;
    uint32_t fail_lw;
    uint32_t fail_rq;
    uint32_t fail_verify;
    uint32_t fail_too_big;
    uint32_t fail_sig;
    uint32_t skip_sym;
} InlStats;

struct IrTemplateLoader {
    SdkImage *img;
    InlStats stats;
    uint32_t max_depth, max_bodies, max_attempts;
    uint8_t *memo;
    uint32_t memo_cap;
    ONE_VEC(WorkItem) work;
};

static void strip_one(IrFunc *f) {
    const IrLinkage orig = f->inlinable_ext == 2u ? IR_EXTERNAL_WEAK : IR_EXTERNAL;
    f->blocks.count = 0;
    f->blocks.items = NULL;
    f->blocks.cap = 0;
    f->is_declaration = true;
    f->linkage = orig;
    f->inlinable_ext = 0;
    f->stage = IR_RAW;
    f->value_count = 0;
    f->block_count = 0;
    f->opened_count = 0;
    f->scopes.count = 0;
    f->scopes.items = NULL;
    f->scopes.cap = 0;
    f->defers.count = 0;
    f->defers.items = NULL;
    f->defers.cap = 0;
    f->race = NULL;
    f->touches = NULL;
}

/* Index comparisons and slice boundaries depend only on stored indices.
 * Keep storage, transcoding and element access visible to later passes. */
bool ir_opt_text_index_query(OneCx *cx, const Dcl *owner, const Dcl *member) {
    if (!ir_opt_module_mode(cx) || !owner || !owner->image || !member || !member->image)
        return false;
    if (member->kind == DCL_ACCESSOR && member->acc == DCL_GET) member = member->parent;
    if (!member) return false;
    if (sv_eq_cstr(owner->name, "Index") && dcl_is_known(cx, dcl_nominal(cx, owner), DCL_K_STRING))
        return sv_eq_cstr(member->name, "orderingValue") || sv_eq_cstr(member->name, "==") ||
               sv_eq_cstr(member->name, "<");
    if (!sv_eq_cstr(member->name, "startIndex") && !sv_eq_cstr(member->name, "endIndex"))
        return false;
    if (cx->options->optimize == ONE_LEVEL_SPEED && dcl_is_known(cx, owner, DCL_K_SUBSTRING))
        return true;
    return sv_eq_cstr(owner->name, "UTF8View") &&
           dcl_is_known(cx, dcl_nominal(cx, owner), DCL_K_SUBSTRING);
}

/* An index query or step can implement a collection witness without
 * exposing element storage. Leave the native count accessor intact for
 * the loop and bounds passes. */
static bool is_index_template(OneCx *cx, const Dcl *owner, const Dcl *written, const IrSig *sig) {
    if (!ir_opt_module_mode(cx) || !dcl_is_known(cx, owner, DCL_K_ARRAY) ||
        sv_eq_cstr(written->name, "count") || sig->error) return false;
    if (sig->param_count == 1 && sig->result_count == 1)
        return dcl_is_known(cx, ty_decl(sig->results[0].ty), DCL_K_INT);
    /* Open the value-returning steps as well as the in-place step.
     * Use the declared implementation so its overflow checks survive. */
    if (sig->result_count == 1 && written->kind == DCL_FUNC &&
        ((sig->param_count == 2 && sv_eq_cstr(written->name, "index")) ||
         (sig->param_count == 3 && sv_eq_cstr(written->name, "distance"))) &&
        dcl_is_known(cx, ty_decl(sig->results[0].ty), DCL_K_INT)) {
        for (uint32_t p = 0; p + 1 < sig->param_count; ++p)
            if (sig->params[p].ty != sig->results[0].ty ||
                sig->params[p].conv != IR_IN_TRIVIAL) return false;
        return true;
    }
    return sig->param_count == 2 && sig->result_count == 0 &&
           sig->params[0].conv == IR_INDIRECT_INOUT &&
           dcl_is_known(cx, ty_decl(sig->params[0].ty), DCL_K_INT);
}

static bool is_candidate(IrModule *m, SdkImage *img, IrFunc *f, InlStats *st, TlEntry *entry_out) {
    if (!f || !f->is_declaration || f->refused || f->inlinable_ext) return false;
    if (!f->symbol || !f->decl || !f->sig) return false;
    const bool client = f->linkage == IR_SHARED && ir_opt_module_mode(m->cx);
    if (!client && f->linkage != IR_EXTERNAL && f->linkage != IR_EXTERNAL_WEAK) return false;
    if (f->entry != TL_ENTRY_SELF || f->is_dynamic_replaceable) return false;
    if (f->sig->async || f->sig->coro != IR_CORO_NONE ||
        f->sig->rep == IR_REP_C || f->sig->rep == IR_REP_OBJC_METHOD ||
        f->sig->rep == IR_REP_BLOCK || f->sig->rep == IR_REP_WITNESS) {
        return false;
    }

    OneCx *cx = m->cx;
    const Dcl *d = f->decl;
    if (d->kind != DCL_INIT && d->kind != DCL_FUNC && d->kind != DCL_ACCESSOR) return false;
    if (d->kind == DCL_ACCESSOR && (d->flags & DCL_F_IMPLICIT)) return false;

    const Dcl *written = d->kind == DCL_ACCESSOR ? d->parent : d;
    if (!written || !written->image_id) return false;
    /* Layout-aware loop passes need to see the intact operation, including
     * the original substitutions. Opening a storage implementation here
     * would obscure the access path before bounds and uniqueness analysis. */
    const Dcl *owner = dcl_nominal(cx, d);
    if ((ir_opt_spec_uses_layout(cx, owner) && !is_index_template(cx, owner, written, f->sig) &&
         !ir_opt_text_index_query(cx, owner, d)) ||
        dcl_is_known(cx, d, DCL_K_ALLOC_ARRAY) ||
        dcl_is_known(cx, d, DCL_K_FINALIZE_ARRAY) ||
        dcl_is_known(cx, d, DCL_K_DEALLOC_ARRAY)) return false;
    if (!client && !((d->flags | written->flags) & (DCL_F_INLINABLE | DCL_F_TRANSPARENT))) return false;
    if (dcl_reach(cx, d) != (client ? DCL_CLIENT : DCL_EXTERNAL)) return false;
    if (!sdk_ast_with_body(img, written->image_id)) return false;

    TlEntry entry = TL_ENTRY_SELF;
    if (d->kind == DCL_INIT) {
        if (!owner || (owner->kind != DCL_STRUCT && owner->kind != DCL_ENUM &&
            !(owner->kind == DCL_PROTOCOL && d->parent && d->parent->kind == DCL_EXTENSION)))
            return false;
        const char *alloc_sym = sym_func(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_ALLOC});
        const char *init_sym = sym_func(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_INIT});
        if (alloc_sym && strcmp(alloc_sym, f->symbol) == 0) entry = TL_ENTRY_ALLOC;
        else if (init_sym && strcmp(init_sym, f->symbol) == 0) entry = TL_ENTRY_INIT;
        else {
            if (st->enabled) {
                st->skip_sym++;
                fprintf(stderr, "[inlinable] SKIP sym   %s (alloc=%s init=%s got=%s)\n",
                        dcl_full_name(cx, d), alloc_sym ? alloc_sym : "NULL",
                        init_sym ? init_sym : "NULL", f->symbol);
            }
            return false;
        }
    } else {
        const char *expected = sym_func(cx, (TlFuncRef){.decl = d, .entry = entry});
        if (!expected || strcmp(expected, f->symbol) != 0) {
            if (st->enabled) {
                st->skip_sym++;
                fprintf(stderr, "[inlinable] SKIP sym   %s (want=%s got=%s)\n",
                        dcl_full_name(cx, d), expected ? expected : "NULL", f->symbol);
            }
            return false;
        }
    }
    *entry_out = entry;
    return true;
}

static bool materialize_one(IrModule *m, IrFunc *cf, TlEntry entry, InlStats *st) {
    OneCx *cx = m->cx;
    const Dcl *d = cf->decl;
    const uint32_t mark = one_mark(cx);
    uint8_t saved_caps[ONE_CAP_COUNT];
    memcpy(saved_caps, cx->cap_used, sizeof(saved_caps));
    const char *saved_sym = cx->symbol;
    Rq *saved_rq = cx->requests;
    const IrLinkage orig_linkage = cf->linkage;

    IrModule *tmp_m = ir_module_new(cx);
    tmp_m->template_owner = m;
    Rq *tmp_rq = rq_new(cx);
    cx->requests = tmp_rq;
    cx->symbol = cf->symbol;

    const char *fail_stage = NULL;
    uint32_t *fail_counter = NULL;

    const TqApi *tq = tq_check_body(cx, d);
    if (!tq || !one_clean_since(cx, mark)) {
        fail_stage = "tq_check";
        fail_counter = &st->fail_tq;
        goto rollback;
    }

    TtBody *body = tt_build_body(cx, tq, d);
    if (!body || body->refused || !tt_verify_body(cx, body) || !one_clean_since(cx, mark)) {
        fail_stage = "tt_build";
        fail_counter = &st->fail_tt;
        goto rollback;
    }

    body->constant = NULL;
    const bool lowered = d->kind == DCL_INIT
                             ? lw_init(tmp_m, body, d)
                             : lw_body(tmp_m, body, (TlFuncRef){.decl = d, .entry = entry});
    IrFunc *tf = ir_find_func(tmp_m, cf->symbol);
    if (!lowered || !one_clean_since(cx, mark) || !tf || tf->is_declaration ||
        tf->refused || !tf->blocks.count || tf->sig != cf->sig) {
        fail_stage = "lw_body";
        fail_counter = &st->fail_lw;
        goto rollback;
    }

    const bool large = ir_opt_module_mode(cx) && cx->options->optimize == ONE_LEVEL_SPEED;
    const uint32_t rq_before = rq_count(tmp_rq);
    if ((rq_before && (!large || !rq_run_ir(tmp_m))) ||
        tmp_m->keypaths.count || !one_clean_since(cx, mark)) {
        if (st->enabled && cx->refusals.count == mark) {
            fprintf(stderr, "[inlinable] INFO rq_nonempty %s: rq=%u globals=%u keypaths=%u\n",
                    cf->symbol, rq_count(tmp_rq), tmp_m->globals.count, tmp_m->keypaths.count);
        }
        fail_stage = "rq_nonempty";
        fail_counter = &st->fail_rq;
        goto rollback;
    }

    for (uint32_t i = 0; i < tmp_m->globals.count; i++) {
        const IrGlobal *g = tmp_m->globals.items[i];
        uint32_t introduced = 0;
        const bool avail = g && g->symbol &&
            gate_library_symbol(cx, g->symbol, &introduced) == GATE_EXPORT_YES &&
            introduced <= cx->options->min_os;
        if (!large || !g || !g->is_declaration || g->addressor || g->init_once ||
            g->bytes || g->is_tls ||
            (g->linkage != IR_EXTERNAL && g->linkage != IR_EXTERNAL_WEAK) ||
            ir_find_func(m, g->symbol)) {
            fail_stage = "global_ref";
            fail_counter = &st->fail_rq;
            goto rollback;
        }
        const IrGlobal *existing = ir_find_global(m, g->symbol);
        if (existing) {
            if (existing->ty != g->ty || existing->is_tls != g->is_tls ||
                existing->linkage != g->linkage || !existing->is_declaration) {
                fail_stage = "sig_mismatch";
                fail_counter = &st->fail_sig;
                goto rollback;
            }
        } else if (!avail) {
            if (st->enabled) {
                fprintf(stderr, "[inlinable] INFO global_unavail %s: sym=%s\n",
                        cf->symbol, g->symbol);
            }
            fail_stage = "global_ref";
            fail_counter = &st->fail_rq;
            goto rollback;
        }
    }

    const uint32_t requests = rq_count(tmp_rq);
    uint32_t inst_count = 0, definitions = 0;
    for (uint32_t i = 0; i < tmp_m->funcs.count; i++) {
        IrFunc *nf = tmp_m->funcs.items[i];
        const IrFunc *existing = ir_find_func(m, nf->symbol);
        if ((existing && (existing->sig != nf->sig || existing->refused)) ||
            ir_find_global(m, nf->symbol)) {
            fail_stage = "sig_mismatch";
            fail_counter = &st->fail_sig;
            goto rollback;
        }
        if (nf->is_declaration) {
            if ((!existing || existing->is_declaration) && nf->linkage != IR_EXTERNAL &&
                nf->linkage != IR_EXTERNAL_WEAK) {
                fail_stage = "missing_local";
                fail_counter = &st->fail_rq;
                goto rollback;
            }
            continue;
        }
        if (nf != tf && (!large || (nf->linkage != IR_SHARED && nf->linkage != IR_PRIVATE))) {
            fail_stage = "multi_fn";
            fail_counter = &st->fail_rq;
            goto rollback;
        }
        if (++definitions > (large ? 64u : 32u) || nf->blocks.count > (large ? 64u : INL_MAX_BLOCKS)) {
            if (st->enabled) {
                fprintf(stderr, "[inlinable] INFO too_big %s: defs=%u fn=%s blocks=%u\n",
                        cf->symbol, definitions, nf->symbol ? nf->symbol : "?", nf->blocks.count);
            }
            fail_stage = "too_big";
            fail_counter = &st->fail_too_big;
            goto rollback;
        }
        bool ok = !nf->refused && nf->blocks.count && ir_verify_func(tmp_m, nf);
        if (ok && nf->stage == IR_RAW) {
            ok = ir_escape_pass(tmp_m, nf) && ir_access_pass(tmp_m, nf) &&
                 ir_init_pass(tmp_m, nf) && ir_verify_func(tmp_m, nf) &&
                 ir_region_pass(tmp_m, nf) && lw_open_destroys(tmp_m, nf);
        }
        if (cx->scratch) arena_reset(cx->scratch);
        if (!ok || !one_clean_since(cx, mark) ||
            tmp_m->keypaths.count || rq_count(tmp_rq) != requests) {
            fail_stage = "ir_verify";
            fail_counter = &st->fail_verify;
            goto rollback;
        }
        for (uint32_t b = 0; b < nf->blocks.count; b++) {
            for (const IrInst *in = nf->blocks.items[b]->first; in; in = in->next) {
                if ((in->at.global && (in->at.global->id >= tmp_m->globals.count ||
                                       tmp_m->globals.items[in->at.global->id] != in->at.global)) ||
                    (in->at.func && in->at.func->module != tmp_m) ||
                    (in->at.func2 && in->at.func2->module != tmp_m)) {
                    fail_stage = "foreign_ref";
                    fail_counter = &st->fail_rq;
                    goto rollback;
                }
                if (++inst_count > (large ? 2048u : INL_MAX_INSTS)) {
                    if (st->enabled) {
                        fprintf(stderr, "[inlinable] INFO too_big %s: insts>%u fn=%s blocks=%u\n",
                                cf->symbol, large ? 2048u : INL_MAX_INSTS,
                                nf->symbol ? nf->symbol : "?", nf->blocks.count);
                    }
                    fail_stage = "too_big";
                    fail_counter = &st->fail_too_big;
                    goto rollback;
                }
            }
        }
    }

    /* First intern all identities, including mutually recursive helpers.
     * Then move the verified bodies and rewrite their edges by temporary id. */
    IrGlobal **gmap = tmp_m->globals.count ? ONE_NEW_N(cx->scratch, IrGlobal *, tmp_m->globals.count) : NULL;
    for (uint32_t i = 0; i < tmp_m->globals.count; i++) {
        IrGlobal *g = tmp_m->globals.items[i];
        gmap[i] = ir_find_global(m, g->symbol);
        if (!gmap[i]) gmap[i] = ir_global(m, g->symbol, g->linkage, g->ty, g->decl);
    }
    IrFunc **map = ONE_NEW_N(cx->scratch, IrFunc *, tmp_m->funcs.count);
    for (uint32_t i = 0; i < tmp_m->funcs.count; i++) {
        IrFunc *nf = tmp_m->funcs.items[i];
        map[i] = ir_find_func(m, nf->symbol);
        if (!map[i]) map[i] = ir_func(m, nf->symbol, nf->linkage, nf->sig, nf->decl);
    }
    for (uint32_t i = 0; i < tmp_m->funcs.count; i++) {
        IrFunc *nf = tmp_m->funcs.items[i], *dest = map[i];
        if (nf->is_declaration || !dest->is_declaration) continue;
        const uint32_t id = dest->id;
        const char *symbol = dest->symbol;
        *dest = *nf;
        dest->symbol = symbol;
        dest->module = m;
        dest->id = id;
        if (nf == tf && orig_linkage != IR_SHARED) {
            dest->inlinable_ext = orig_linkage == IR_EXTERNAL_WEAK ? 2u : 1u;
            dest->linkage = IR_SHARED;
        } else dest->template_helper = true;
        for (uint32_t b = 0; b < dest->blocks.count; b++) {
            IrBlock *bb = dest->blocks.items[b];
            bb->func = dest;
            for (IrInst *in = bb->first; in; in = in->next) {
                if (in->at.global) in->at.global = gmap[in->at.global->id];
                if (in->at.func) in->at.func = map[in->at.func->id];
                if (in->at.func2) in->at.func2 = map[in->at.func2->id];
            }
        }
    }
    cx->requests = saved_rq;
    cx->symbol = saved_sym;
    st->loaded++;
    if (st->enabled) {
        fprintf(stderr, "[inlinable] OK   %s (%s) blocks=%u insts=%u\n",
                dcl_full_name(cx, d), cf->symbol, cf->blocks.count, inst_count);
    }
    return true;

rollback:
    if (fail_counter) (*fail_counter)++;
    if (fail_stage && st->enabled) {
        const char *reason = (cx->refusals.count > mark && cx->refusals.items[mark].text)
                                 ? cx->refusals.items[mark].text
                                 : "(no message)";
        fprintf(stderr, "[inlinable] FAIL %-10s %s (%s): %s\n",
                fail_stage, cf->decl ? dcl_full_name(cx, cf->decl) : "?", cf->symbol, reason);
    }
    cx->refusals.count = mark;
    memcpy(cx->cap_used, saved_caps, sizeof(saved_caps));
    cx->requests = saved_rq;
    cx->symbol = saved_sym;
    if (cx->scratch) arena_reset(cx->scratch);
    return false;
}

/* A concrete witness may have no direct reference anywhere in the input.
 * Discover its template here. The application still has to resolve the full
 * environment and validate the conventions before it can use the body. */
static IrFunc *witness_template(IrModule *m, const IrInst *wm) {
    if (!ir_opt_module_mode(m->cx) || wm->at.conf_count != 1 || !wm->at.confs ||
        !wm->at.decl || !wm->at.ty || ty_is_dependent(wm->at.ty) ||
        ir_opt_ipo_intrinsic(m, wm, wm->at.sig)) return NULL;
    const Conf *self = wm->at.confs[0];
    if (!self || self->kind != CONF_CONCRETE || !self->stated || !self->stated->where ||
        self->type != wm->at.ty || self->stated->iso.kind != DCL_ISO_NONE ||
        self->stated->preconcurrency || self->stated->unavailable) return NULL;
    OneCx *cx = m->cx;
    DclWitness w;
    if (!ir_spec_witness(m, self, wm->at.decl, &w) ||
        !w.decl->image || (w.decl->flags & DCL_F_DYNAMIC) ||
        (w.decl->kind != DCL_FUNC && w.decl->kind != DCL_ACCESSOR && w.decl->kind != DCL_INIT) ||
        dcl_isolation(cx, w.decl).kind != DCL_ISO_NONE) return NULL;
    const DclReach reach = dcl_reach(cx, w.decl);
    if (reach != DCL_EXTERNAL && reach != DCL_CLIENT) return NULL;
    TlFuncRef ref = {.decl = w.decl, .entry = w.decl->kind == DCL_INIT ? TL_ENTRY_ALLOC : TL_ENTRY_SELF};
    const char *name = sym_func(cx, ref);
    if (!name || ir_find_global(m, name)) return NULL;
    IrFunc *known = ir_find_func(m, name);
    if (known) return known;
    const IrSig *sig = tl_sig_of(cx, ref);
    SymLink link;
    if (!sig || sig->async || sig->coro != IR_CORO_NONE || sig->rep != IR_REP_METHOD ||
        !sym_link(cx, ref, &link)) return NULL;
    IrLinkage linkage = reach == DCL_CLIENT ? IR_SHARED : link.weak_import ? IR_EXTERNAL_WEAK : IR_EXTERNAL;
    return ir_func(m, name, linkage, sig, w.decl);
}

static void enqueue_callees(IrModule *m, const IrFunc *fn, uint32_t depth) {
    struct IrTemplateLoader *loader = m->templates;
    Arena *a = m->cx->arena;
    for (uint32_t b = 0; b < fn->blocks.count; b++) {
        const IrBlock *bb = fn->blocks.items[b];
        for (const IrInst *in = bb->first; in; in = in->next) {
            IrFunc *target = NULL;
            if (in->op == IR_WITNESS_METHOD_OP) {
                const uint32_t mark = one_mark(m->cx);
                target = witness_template(m, in);
                if (!one_clean_since(m->cx, mark)) {
                    m->cx->refusals.count = mark;
                    continue;
                }
            } else if (in->op == IR_FUNCTION_REF_OP || in->op == IR_APPLY_OP ||
                       in->op == IR_BEGIN_APPLY_OP || in->op == IR_TRY_APPLY_OP) {
                target = in->at.func;
                if (!target && in->operand_count && in->operands[0]->def &&
                    in->operands[0]->def->op == IR_FUNCTION_REF_OP)
                    target = in->operands[0]->def->at.func;
            }
            if (!target || !target->is_declaration) continue;
            if (target->id >= loader->memo_cap) {
                const uint32_t old = loader->memo_cap;
                uint32_t cap = old ? old : 128u;
                while (cap <= target->id) cap *= 2u;
                uint8_t *memo = ONE_NEW_N(a, uint8_t, cap);
                if (old) memcpy(memo, loader->memo, old);
                loader->memo = memo;
                loader->memo_cap = cap;
            }
            if (loader->memo[target->id] != MEMO_UNSEEN) continue;
            loader->memo[target->id] = MEMO_QUEUED;
            *ONE_PUSH(a, &loader->work) = (WorkItem){.f = target, .depth = depth};
        }
    }
}

/* A template may call a residual exported routine. Only trust a strong
 * export known to be present at the deployment target. */
bool ir_opt_available_import(IrModule *m, const IrFunc *f) {
    if (!ir_opt_module_mode(m->cx) || f->linkage != IR_EXTERNAL ||
        f->is_dynamic_replaceable || !f->symbol) return false;
    uint32_t introduced = 0;
    return gate_library_symbol(m->cx, f->symbol, &introduced) == GATE_EXPORT_YES &&
           introduced <= m->cx->options->min_os;
}

static void prune_open_bodies(IrModule *m, InlStats *st, bool keep_generic_dispatch) {
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < m->funcs.count; i++) {
            IrFunc *f = m->funcs.items[i];
            if (!f || !f->inlinable_ext || f->is_declaration) continue;
            bool bad = false;
            for (uint32_t b = 0; b < f->blocks.count && !bad; b++) {
                const IrBlock *bb = f->blocks.items[b];
                for (const IrInst *in = bb->first; in; in = in->next) {
                    if (!keep_generic_dispatch && f->generics &&
                        (in->op == IR_WITNESS_METHOD_OP || in->op == IR_CLASS_METHOD_OP)) {
                        bad = true;
                        break;
                    }
                    IrFunc *target = NULL;
                    if (in->op == IR_FUNCTION_REF_OP || in->op == IR_APPLY_OP ||
                        in->op == IR_BEGIN_APPLY_OP || in->op == IR_TRY_APPLY_OP) {
                        target = in->at.func;
                    }
                    if (target && target->is_declaration && !target->inlinable_ext &&
                        !ir_opt_available_import(m, target)) {
                        bad = true;
                        break;
                    }
                }
            }
            if (bad) {
                if (st && st->enabled) {
                    fprintf(stderr, "[inlinable] PRUNE %s (%s)\n",
                            f->decl ? dcl_full_name(m->cx, f->decl) : "?", f->symbol);
                }
                strip_one(f);
                if (st) st->pruned++;
                changed = true;
            }
        }
    }
}

void ir_opt_inlinable_prune(IrModule *m) {
    if (!m) return;
    if (m->templates) prune_open_bodies(m, &m->templates->stats, false);
}

bool ir_opt_inlinable_expand(IrModule *m, IrFunc *const *batch, uint32_t count) {
    struct IrTemplateLoader *loader = m->templates;
    if (!loader) return false;
    InlStats *st = &loader->stats;
    if (st->loaded >= loader->max_bodies || st->candidates >= loader->max_attempts) return false;
    const uint32_t initial = st->loaded;
    loader->work.count = 0;
    for (uint32_t i = 0; i < count; i++) {
        IrFunc *fn = batch[i];
        if (fn && !fn->is_declaration && !fn->refused && fn->blocks.count)
            enqueue_callees(m, fn, 1u);
    }
    for (uint32_t head = 0; head < loader->work.count; head++) {
        if (st->loaded >= loader->max_bodies || st->candidates >= loader->max_attempts) break;
        const WorkItem item = loader->work.items[head];
        IrFunc *cf = item.f;
        TlEntry entry = TL_ENTRY_SELF;
        const uint32_t mark = one_mark(m->cx);
        if (!is_candidate(m, loader->img, cf, st, &entry) || !one_clean_since(m->cx, mark)) {
            m->cx->refusals.count = mark;
            loader->memo[cf->id] = MEMO_FAILED;
            continue;
        }
        st->candidates++;
        const uint32_t before = m->funcs.count;
        if (!materialize_one(m, cf, entry, st)) {
            loader->memo[cf->id] = MEMO_FAILED;
            continue;
        }
        loader->memo[cf->id] = MEMO_LOADED;
        if (item.depth == loader->max_depth) continue;
        enqueue_callees(m, cf, item.depth + 1u);
        for (uint32_t n = before; n < m->funcs.count; n++)
            if (m->funcs.items[n]->template_helper)
                enqueue_callees(m, m->funcs.items[n], item.depth + 1u);
    }
    if (initial == st->loaded) return false;
    prune_open_bodies(m, st, true);
    return true;
}

void ir_opt_inlinable_load(IrModule *m) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize == ONE_LEVEL_NONE ||
        !m->cx->requests || m->templates) return;
    SdkImage *img = dcl_sdk_image(m->cx);
    if (!img) return;
    const bool is_size = m->cx->options->optimize == ONE_LEVEL_SIZE;
    const bool large = !is_size && ir_opt_module_mode(m->cx);
    m->templates = ONE_NEW(m->cx->arena, struct IrTemplateLoader);
    *m->templates = (struct IrTemplateLoader){
        .img = img, .stats.enabled = getenv("RAPIDC_INLINABLE_STATS") != NULL,
        .max_depth = large ? INL_MAX_DEPTH_MODULE : INL_MAX_DEPTH,
        .max_bodies = is_size ? INL_MAX_BODIES_OS : large ? 768u : INL_MAX_BODIES_O,
        .max_attempts = is_size ? INL_MAX_ATTEMPTS_OS : large ? 1024u : INL_MAX_ATTEMPTS_O,
    };
    (void)ir_opt_inlinable_expand(m, m->funcs.items, m->funcs.count);
}

void ir_opt_inlinable_strip(IrModule *m) {
    if (!m) return;
    if (m->templates && m->templates->stats.enabled) {
        const InlStats *st = &m->templates->stats;
        fprintf(stderr,
                "[inlinable] SUMMARY candidates=%u loaded=%u pruned=%u kept=%u "
                "fail_tq=%u fail_tt=%u fail_lw=%u fail_rq=%u fail_verify=%u fail_too_big=%u fail_sig=%u skip_sym=%u\n",
                st->candidates, st->loaded, st->pruned, st->loaded - st->pruned, st->fail_tq,
                st->fail_tt, st->fail_lw, st->fail_rq, st->fail_verify, st->fail_too_big, st->fail_sig, st->skip_sym);
    }
    m->templates = NULL;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (!f || !f->inlinable_ext) continue;
        strip_one(f);
    }
}
