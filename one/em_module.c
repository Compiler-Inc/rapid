#include "dbg.h"
#include "em_internal.h"
#include "em_regcache.h"
#include "em_memo.h"
#include "abi_internal.h"
#include "gate.h"
#include "sym_rt.h"

#include <mach-o/loader.h>
#include <stdlib.h>

void ev_reset_outlined(EmModule *em);
bool ev_emit_outlined(EmModule *em);

/* Static extended existential shape descriptors are emitted on all deployment targets; only
 * unguarded runtime metadata instantiation requires macOS 13 / iOS 16. */
EmModule *em_module_new(OneCx *cx, IrModule *ir, CgModule *cg) {
    if (!cx || !cx->arena) return NULL;
    if (!cx->scratch || !ir || ir->cx != cx || !cg) {
        one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "invalid emission context");
        return NULL;
    }
    MeBuilder *me = &cg->me;
    if (!me_ok(me) || !me_section(me, cg->secs.text) || me->secs[cg->secs.text].is_zerofill) {
        em_object_error(cx, me, one_no_loc());
        return NULL;
    }
    EmModule *em = ONE_NEW(cx->arena, EmModule);
    em->cx = cx;
    em->ir = ir;
    em->cg = cg;
    em->me = me;
    me->track_sec_plus1 = cg->secs.text + 1;
    if (cg->module_name && *cg->module_name) {
        RtDecl *module = ONE_NEW(cx->arena, RtDecl);
        *module = (RtDecl){.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = cg->module_name};
        em->rt = ONE_NEW(cx->arena, RtEmit);
        *em->rt = (RtEmit){.mod = cg, .arena = cx->arena, .module = module,
                           .minos = cx->options ? cx->options->min_os : 0,
                           .exported = cx->options && cx->options->testable, .shapes = true,
                           .foreign = em_need_foreign, .foreign_cx = em,
                           .objc_protocol = em_objc_protocol, .objc_protocol_cx = em};
        sym_rt_members(cx, em->rt);
        sym_rt_names(cx, em->rt);
    }
    if (cx->options && cx->options->debug_lines && !em_debug_begin(em)) return NULL;
    if (cx->options && cx->options->debug_lines && cx->options->debug_variables && !dbg_begin(em)) return NULL;
    ev_reset_outlined(em);
    return em;
}

bool em_range(EmModule *em, EmRange r) {
    MeSec *s = me_section(em->me, r.section);
    if (!s) return em_object_error(em->cx, em->me, one_no_loc());
    if ((unsigned)r.kind > EM_RANGE_PAD || r.start >= r.end || r.end > s->len ||
        (r.kind == EM_RANGE_CODE && (!r.symbol || ((r.start | r.end) & 3u))) ||
        (r.kind == EM_RANGE_PAD && r.symbol) || (r.resume && r.kind != EM_RANGE_CODE))
        return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(),
                          "invalid range in section %d [%u,%u)", r.section, r.start, r.end);
    if (r.symbol) r.symbol = one_printf(em->cx->arena, "%s", r.symbol);
    *ONE_PUSH(em->cx->arena, &em->ranges) = r;
    return true;
}

bool em_instruction(EmFn *e, const IrInst *inst) {
    static const struct {
        const char *name;
        bool (*emit)(EmFn *, const IrInst *);
    } handlers[IR_OP_COUNT] = {
#define IR_OP(ID, name, operands, results, attrs, flags) [IR_##ID##_OP] = {#name, em_op_##name},
#include "ir_ops.def"
    };
    EmFnState *state = e->state;
    if (state->fused_through) {
        if (inst == state->fused_through) state->fused_through = NULL;
        return em_ok(e);
    }
    state->inst = inst;
    state->scratch_used = 0;
    state->held = 0;
    if (!em_ok(e) || !one_use(e->cx, ONE_EMIT, ONE_CAP_BASE, inst->loc)) return false;
    if (inst->op != IR_COND_BR_OP && inst->op != IR_COND_FAIL_OP) state->has_last_cmp = false;
    if ((unsigned)inst->op >= IR_OP_COUNT || !handlers[inst->op].emit)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, inst, "invalid IR opcode");
    if (e->em->debug) em_debug_loc(e, inst->loc);
    if (e->em->dbg) dbg_at(e, inst->scope);
    bool ok = em_ok(e) && handlers[inst->op].emit(e, inst);
    if (!ok && em_ok(e))
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, inst,
                         "cannot emit %s", handlers[inst->op].name);
    return ok && em_ok(e);
}

bool em_blocks(EmFn *e) {
    for (uint32_t n = 0; n < e->f->blocks.count; ++n) {
        const IrBlock *block = e->f->blocks.items[n];
        if (!block || block->id >= e->f->block_count || !block->first)
            return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->f->loc,
                              "invalid basic block at position %u", n);
        e->state->inst = NULL;
        em_place(e, e->labels[block->id]);
        if (e->frame == EM_SYNC) {
            EmMemo *memo = NULL;
            bool tried = false;
            for (const IrInst *i = block->first; i; i = i->next) {
                if (em_memo_is_barrier(e, i)) {
                    if (memo) {
                        em_memo_block_close(e, memo);
                        memo = NULL;
                    }
                    tried = false;
                    if (!em_instruction(e, i)) return false;
                    continue;
                }
                if (!tried) {
                    memo = em_memo_block_open(e, i);
                    tried = true;
                }
                if (!em_instruction(e, i)) return false;
            }
            if (memo) em_memo_block_close(e, memo);
        } else {
            for (const IrInst *i = block->first; i; i = i->next)
                if (!em_instruction(e, i)) return false;
        }
    }
    return true;
}

bool em_stack_function(EmModule *em, IrFunc *f, EmFrame frame) {
    OneCx *cx = em->cx;
    EmFnState state = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    const char *why;
    EmFn e = {.em = em, .cx = cx, .f = f, .frame = frame, .state = &state,
              .plan = &plan, .abi = abi_entry_checked(cx, f, &why)};
    if (!e.abi)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->loc,
                          "unknown entry calling convention for %s", why);
    if (!em_plan(&e, &plan) || !em_ok(&e)) return false;

    /* The builder and the range each retain a copy of the name. */
    const char *name = one_printf(cx->scratch, "_%s", f->symbol);
    uint32_t start;
    if (!em_define_symbol(em, f->loc, name, f->linkage, em->cg->secs.text, 2, &start) ||
        !em_prologue(&e) || !em_ok(&e) || !em_blocks(&e)) return false;
    state.inst = NULL;
    if (!em_patch_branches(&e) || !em_ok(&e)) return false;
    if (em->dbg) dbg_body(&e);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = em->cg->secs.text,
                                   .start = start, .end = em_pc(&e), .symbol = name,
                                   .says_saves = true, .saves = em_saves(&plan)});
}

/* Record in (__TEXT,__swift5_entry) pointing to the program entry symbol, with flags matching the ABI
 * (1 for @main, 0 for top-level script). Used by app extension hosts when launching via _NSExtensionMain. */
static bool entry_record(EmModule *em, const IrFunc *f) {
    MeBuilder *me = em->me;
    const int sec = me_sec(me, "__TEXT", "__swift5_entry", 2, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
    if (sec < 0) return em_object_error(em->cx, me, f->loc);
    const char *name = "l_entry_point";
    const char *target = one_printf(em->cx->scratch, "_%s", f->symbol);
    uint32_t start;
    if (!em_define_symbol(em, f->loc, name, IR_PRIVATE, sec, 2, &start)) return false;
    me_emit_rel32(me, sec, target, name, 0);
    me_emit_u32(me, sec, f->program_entry == IR_ENTRY_MAIN ? 1u : 0u);
    if (!me_ok(me)) return em_object_error(em->cx, me, f->loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = sec, .start = start, .end = start + 8,
                                  .symbol = name});
}

static bool is_release_noop_stdlib(const EmModule *em, const IrFunc *f) {
    if (!em || !em->cx || !em->cx->options || em->cx->options->optimize == ONE_LEVEL_NONE) return false;
    if (em->debug || em->dbg || f->linkage != IR_SHARED || f->is_declaration || !f->sig) return false;
    if (f->sig->async || f->sig->coro || f->sig->error) return false;
    const char *s = f->symbol;
    if (!s) return false;
    if (strcmp(s, "$ss27_finalizeUninitializedArrayySayxGABnlF") == 0)
        return f->sig->param_count == 1 && f->sig->result_count == 1;
    if (strcmp(s, "$sSa12_endMutationyyF") == 0 ||
        strcmp(s, "$ss12_ArrayBufferV14endCOWMutationyyF") == 0 ||
        strcmp(s, "$ss14_BridgeStorageV14endCOWMutationyyF") == 0)
        return f->sig->param_count == 1 && f->sig->result_count == 0;
    return false;
}

static bool emit_release_noop(EmModule *em, const IrFunc *f) {
    const char *name = one_printf(em->cx->scratch, "_%s", f->symbol);
    const int text = em->cg->secs.text;
    uint32_t start = 0;
    if (!em_define_symbol(em, f->loc, name, f->linkage, text, 2, &start)) return false;
    me_emit_u32(em->me, text, 0xd65f03c0u); /* ret */
    if (!me_ok(em->me)) return em_object_error(em->cx, em->me, f->loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text,
                                  .start = start, .end = start + 4,
                                  .symbol = name, .says_saves = true, .saves = 0});
}

static bool emit_body(EmModule *em, IrFunc *f) {
    OneCx *cx = em->cx;
    if (!one_use(cx, ONE_EMIT, ONE_CAP_BASE, f->loc)) return false;
    if (em->body_open || !f->symbol || !*f->symbol || !f->sig ||
        (f->module && f->module != em->ir) || f->refused)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, f->loc,
                          "invalid function or nested body emission");
    if (f->is_declaration) {
        if (f->blocks.count)
            return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, f->loc,
                              "a declaration has a body");
        return true; /* A reference creates the undefined object symbol. */
    }
    if (f->stage != IR_CANONICAL || !f->blocks.count || !f->blocks.items ||
        (unsigned)f->linkage > IR_PRIVATE)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, f->loc,
                          "expected a canonical function definition");
    if (is_release_noop_stdlib(em, f)) return emit_release_noop(em, f);
    if (f->sig->async) return em_async_function(em, f);
    if (f->sig->coro) return em_coro_function(em, f);
    em->body_open = true;
    bool ok = em_stack_function(em, f, EM_SYNC);
    em->body_open = false;
    if (ok && f->program_entry) ok = entry_record(em, f);
    return ok;
}

bool em_function(EmModule *em, IrFunc *f) {
    if (!em || !f) return false;
    OneCx *cx = em->cx;
    const char *outer = cx->symbol;
    cx->symbol = f->symbol;
    uint32_t mark = one_mark(cx);
    bool ok = me_ok(em->me) && emit_body(em, f);
    if (one_clean_since(cx, mark)) {
        if (!me_ok(em->me)) ok = em_object_error(cx, em->me, f->loc);
        else if (em->rt && em->rt->error)
            ok = one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->loc, "%s", em->rt->error);
        else if (!ok) ok = one_refuse(cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, f->loc,
                                      "cannot emit function body");
    }
    cx->symbol = outer;
    return ok && one_clean_since(cx, mark);
}

static bool check_global(OneCx *cx, const IrGlobal *g, SrcLoc loc) {
    if (!one_use(cx, ONE_EMIT, ONE_CAP_GLOBALS, loc)) return false;
    if (!g || !g->symbol || !*g->symbol || !g->ty || (unsigned)g->linkage > IR_EXTERNAL_WEAK ||
        ((g->linkage == IR_EXTERNAL || g->linkage == IR_EXTERNAL_WEAK) && !g->is_declaration))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc, "invalid global storage");
    return true;
}

/* `fixed` false: only the runtime knows the size, and em_global.c the form of the storage. */
static const TlInfo *global_layout(OneCx *cx, const IrGlobal *g, SrcLoc loc) {
    const TlInfo *info = tl_info(cx, g->ty, NULL);
    if (info && info->is.known && !info->fixed && !g->is_static) return info;
    if (!info || !info->is.known || !info->fixed || !info->align || (info->align & (info->align - 1))) {
        const char *reason = !info || !info->is.known ? tl_info_gap(cx, g->ty, NULL) :
                             !info->fixed ? "dynamic size" : "invalid alignment";
        one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_GLOBALS, loc,
                   "no fixed storage layout for %s (%s, %s)", g->symbol, abi_type_category(g->ty), reason);
        return NULL;
    }
    return info;
}

static StrView next_part(StrView *rest) {
    uint32_t end = 0, from = 0;
    while (end < rest->len && rest->ptr[end] != ',') end++;
    StrView part = sv_make(rest->ptr, end);
    *rest = end < rest->len ? sv_make(rest->ptr + end + 1, rest->len - end - 1) : sv_empty();
    while (from < part.len && part.ptr[from] == ' ') from++;
    part = sv_make(part.ptr + from, part.len - from);
    while (part.len && part.ptr[part.len - 1] == ' ') part.len--;
    return part;
}

/* The section `segment,name[,type[,attributes]]` as the assembler writes it. -1 after a refusal. */
static int named_section(EmModule *em, const IrGlobal *g, SrcLoc loc) {
    OneCx *cx = em->cx;
    StrView rest = g->section;
    const StrView segment = next_part(&rest), name = next_part(&rest), type = next_part(&rest), attributes = next_part(&rest);
    if (!segment.len || !name.len || segment.len > 16 || name.len > 16) {
        one_refuse(cx, ONE_EMIT, ONE_WHY_SOURCE, ONE_CAP_GLOBALS, loc, "'%.*s' names no section: a segment and a name of at most 16 letters are needed",
                   (int)g->section.len, g->section.ptr);
        return -1;
    }
    const bool keeps = sv_eq_cstr(attributes, "no_dead_strip");
    if ((type.len && !sv_eq_cstr(type, "regular")) || (attributes.len && !keeps && !sv_eq_cstr(attributes, "none")) || rest.len) {
        one_refuse(cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, loc, "a section of a kind of its own");
        return -1;
    }
    const int si = me_sec(em->me, one_printf(cx->scratch, "%.*s", (int)segment.len, segment.ptr),
                          one_printf(cx->scratch, "%.*s", (int)name.len, name.ptr), 0, 0);
    if (si >= 0 && keeps) em->me->secs[si].flags |= S_ATTR_NO_DEAD_STRIP;
    if (si < 0 || (em->me->secs[si].flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))) {
        if (me_ok(em->me)) one_refuse(cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, loc, "a value among the instructions");
        else em_object_error(cx, em->me, loc);
        return -1;
    }
    return si;
}

static bool emit_storage(EmModule *em, const IrGlobal *g, SrcLoc loc) {
    OneCx *cx = em->cx;
    if (!check_global(cx, g, loc)) return false;
    if (em->body_open)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc,
                          "global definition inside a function");
    if (g->is_declaration) return true;
    enum { BUFFER_BYTES = 24, BUFFER_ALIGN = 8 };
    const TlInfo *info = global_layout(cx, g, loc);
    if (!info) return false;
    const uint32_t size = info->fixed ? info->size : BUFFER_BYTES, align = info->fixed ? info->align : BUFFER_ALIGN;
    if ((g->is_static && (g->byte_count != info->size || (g->byte_count && !g->bytes))) ||
        (!g->is_static && g->byte_count))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc,
                          "initializer does not match the storage of %s", g->symbol);
    if ((g->init_once || g->token) && (g->is_static || !g->addressor))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, loc,
                          "invalid once initialization for %s", g->symbol);

    /* A let initialized by code still needs writable storage. An empty
     * value needs one addressable byte, just as an empty frame object does. */
    if (g->section.len && !g->is_static)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc, "a section for %s without its value", g->symbol);
    int si = g->section.len ? named_section(em, g, loc) : !g->is_static ? em->cg->secs.bss :
             !g->is_let ? em->cg->secs.data : g->ref_count ? em->cg->secs.data_const : em->cg->secs.text_const;
    if (si < 0) return false;
    MeSec *s = me_section(em->me, si);
    if (!me_ok(em->me)) return em_object_error(cx, em->me, loc);     /* from something before */
    if (!s || si == em->cg->secs.text || s->is_zerofill == g->is_static)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc, "invalid storage section");
    uint32_t align_p2 = 0, start;
    for (uint32_t a = align; a > 1; a >>= 1) ++align_p2;
    const char *name = one_printf(cx->scratch, "_%s", g->symbol);
    /* Memory without bytes is no symbol for other files: they get its address, whatever it is, from the addressor. */
    if (!em_define_symbol(em, loc, name, size || g->is_used ? g->linkage : IR_PRIVATE, si, align_p2, &start)) return false;
    if (g->is_used) em->me->syms[me_find_sym(em->me, name)].is_kept = true;
    me_emit(em->me, si, g->byte_count ? g->bytes : NULL, size ? size : 1);
    for (uint32_t i = 0; i < g->ref_count; i++) {
        const IrGlobalRef *ref = &g->refs[i];
        if (ref->at % 8 || ref->at + 8 > g->byte_count)
            return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_GLOBALS, loc, "an address outside of the value of %s", g->symbol);
        const int symbol = me_undef(em->me, one_printf(cx->scratch, "_%s", ref->func->symbol));
        me_add_reloc(em->me, si, start + ref->at, symbol, 0, 3, 1, ARM64_RELOC_UNSIGNED);
    }
    if (!me_ok(em->me)) return em_object_error(cx, em->me, loc);
    if (em->dbg) dbg_global(em, g);
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = si, .start = start,
                                  .end = (uint32_t)s->len, .symbol = name});
}

bool em_global(EmModule *em, IrGlobal *g) {
    if (!em || !g) return false;
    OneCx *cx = em->cx;
    const char *outer = cx->symbol;
    cx->symbol = g->symbol;
    uint32_t mark = one_mark(cx);
    bool ok = emit_storage(em, g, g->decl ? g->decl->loc : one_no_loc());
    cx->symbol = outer;
    return ok && one_clean_since(cx, mark);
}

bool em_op_alloc_global(EmFn *e, const IrInst *i) {
    const IrGlobal *g = i->at.global;
    if (!check_global(e->cx, g, i->loc)) return false;
    if (g->is_declaration)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_GLOBALS, i, "cannot allocate imported storage");
    /* The module writes each fixed allocation exactly once, independently
     * of how many times control reaches this instruction. */
    const TlInfo *info = global_layout(e->cx, g, i->loc);
    return info && (info->fixed || em_global_allocate(e, g)) && em_ok(e);
}

static bool global_destination(EmFn *e, const IrInst *i) {
    if (!check_global(e->cx, i->at.global, i->loc)) return false;
    if (i->result_count != 1 || !i->results || !i->results[0] || !i->results[0]->is_addr)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_GLOBALS, i, "expected a global address result");
    return true;
}

bool em_op_global_addr(EmFn *e, const IrInst *i) {
    const IrGlobal *g = i->at.global;
    const TlInfo *info = global_destination(e, i) ? global_layout(e->cx, g, i->loc) : NULL;
    if (!info) return false;
    if (g->is_tls) {
        if (!info->fixed)
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, i,
                             "thread-local storage of unknown size");
        if (!g->is_declaration)
            return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, i,
                             "thread-local storage defined in this module");
        const char *name = one_printf(e->cx->scratch, "_%s", g->symbol);
        MeBuilder *me = e->em->me;
        int text = e->em->cg->secs.text;
        int sym = me_undef(me, name);
        if (sym < 0 || !me_ok(me)) return em_object_error(e->cx, me, i->loc);
        size_t off0 = me_emit_u32(me, text, 0x90000000u); /* adrp x0, sym@TLVPPAGE */
        me_add_reloc(me, text, (uint32_t)off0, sym, 1, 2, 1, ARM64_RELOC_TLVP_LOAD_PAGE21);
        size_t off1 = me_emit_u32(me, text, 0xF9400000u); /* ldr x0, [x0, sym@TLVPPAGEOFF] */
        me_add_reloc(me, text, (uint32_t)off1, sym, 0, 2, 1, ARM64_RELOC_TLVP_LOAD_PAGEOFF12);
        em_word(e, 0xF9400008u); /* ldr x8, [x0] */
        em_word(e, 0xD63F0100u); /* blr x8 */
        em_regcache_clear(e);
        em_put(e, 0, i->results[0]);
        return em_ok(e);
    }
    if (info->fixed) em_symbol(e, 9, g->symbol, !g->is_declaration);
    else if (!em_global_project(e, g)) return false;
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_global_init_addr(EmFn *e, const IrInst *i) {
    if (!global_destination(e, i)) return false;
    /* The addressor owns the once protocol, including the token shared
     * by several bindings. Calling the initializer directly would race. */
    const IrFunc *f = i->at.global->addressor;
    const IrSig *sig = f ? f->sig : NULL;
    if (!sig || !f->symbol || !*f->symbol || f->refused ||
        sig->rep != IR_REP_THIN || sig->generics || sig->async || sig->coro || sig->error ||
        sig->param_count || sig->result_count != 1 || !sig->results ||
        sig->results->conv != IR_OUT_TRIVIAL || !ty_is(sig->results->ty, TY_BUILTIN) ||
        !sv_eq_cstr(sig->results->ty->as.builtin, "RawPointer"))
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_GLOBALS, i,
                         "expected a thin () -> RawPointer addressor");
    const AbiCall *call = abi_call(e->cx, sig);
    if (!call || call->arg_count || call->stack_size || call->results.indirect ||
        call->results.count != 1 || call->results.piece_count != 1 ||
        !call->results.pieces || !call->results.spots || call->results.pieces[0].size != 8 ||
        call->results.spots[0].where != ABI_X || call->results.spots[0].reg != 0)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_GLOBALS, i, "unknown addressor calling convention");
    em_runtime(e, f->symbol);
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

/* Which form the records for reflection have. The linker keeps one of all objects. The writer of protocol
 * descriptors that is shared with the other path adds it by itself. */
static bool reflection_version(EmModule *em) {
    enum { REFLECTION_VERSION = 3 };
    MeBuilder *me = em->me;
    const int text = em->cg->secs.text_const;
    const char *name = "___swift_reflection_version";
    if (me_find_sym(me, name) >= 0) return true;
    if (!me_section(me, text)) return em_object_error(em->cx, me, one_no_loc());
    if (me_find_sym(me, name) >= 0) return true;            /* a protocol brings it along (cg_mod_ensure_header) */
    me_align(me, text, 1);
    const uint32_t start = (uint32_t)me->secs[text].len;
    me_def_here(me, name, text, true, true, true);
    me_emit_u16(me, text, REFLECTION_VERSION);
    if (!me_ok(me)) return em_object_error(em->cx, me, one_no_loc());
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = text, .start = start, .end = start + 2, .symbol = name});
}

typedef struct DsRange {
    uint32_t range_idx;
    uint32_t start;
    uint32_t end;
    uint32_t new_start;
    uint32_t rel_begin;
    uint32_t rel_end;
} DsRange;

typedef struct DsRelIdx {
    uint32_t addr;
    uint32_t idx;
} DsRelIdx;

static int cmp_ds_range(const void *a, const void *b) {
    const DsRange *ra = a, *rb = b;
    return ra->start < rb->start ? -1 : ra->start > rb->start ? 1 : 0;
}

static int cmp_ds_rel(const void *a, const void *b) {
    const DsRelIdx *ra = a, *rb = b;
    if (ra->addr != rb->addr) return ra->addr < rb->addr ? -1 : 1;
    return ra->idx < rb->idx ? -1 : ra->idx > rb->idx ? 1 : 0;
}

static int find_ds_range(const DsRange *rs, uint32_t n, uint32_t off) {
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (off < rs[mid].start) hi = mid;
        else if (off >= rs[mid].end) lo = mid + 1u;
        else return (int)mid;
    }
    return -1;
}

static bool ds_text_reloc_ok(uint32_t rt) {
    return rt == ARM64_RELOC_BRANCH26 || rt == ARM64_RELOC_PAGE21 ||
           rt == ARM64_RELOC_PAGEOFF12 || rt == ARM64_RELOC_GOT_LOAD_PAGE21 ||
           rt == ARM64_RELOC_GOT_LOAD_PAGEOFF12 || rt == ARM64_RELOC_TLVP_LOAD_PAGE21 ||
           rt == ARM64_RELOC_TLVP_LOAD_PAGEOFF12 || rt == ARM64_RELOC_ADDEND;
}

static bool ds_word_branches_outside(uint32_t w, uint32_t pc, uint32_t start, uint32_t end) {
    int64_t delta = 0;
    if ((w & 0x7c000000u) == 0x14000000u) {
        /* b / bl */
        delta = (int64_t)((int32_t)(w << 6) >> 6) * 4;
    } else if ((w & 0xff000010u) == 0x54000000u) {
        /* b.cond */
        delta = (int64_t)((int32_t)(w << 8) >> 13) * 4;
    } else if ((w & 0x7e000000u) == 0x34000000u) {
        /* cbz / cbnz */
        delta = (int64_t)((int32_t)(w << 8) >> 13) * 4;
    } else if ((w & 0x7e000000u) == 0x36000000u) {
        /* tbz / tbnz */
        delta = (int64_t)((int32_t)(w << 13) >> 18) * 4;
    } else if ((w & 0x9f000000u) == 0x10000000u) {
        /* adr */
        int64_t imm = (int64_t)(((w >> 5) & 0x7ffffu) << 2 | ((w >> 29) & 3u));
        if (imm & (INT64_C(1) << 20)) imm -= (INT64_C(1) << 21);
        delta = imm;
    } else {
        return false;
    }
    int64_t target = (int64_t)pc + delta;
    return target < (int64_t)start || target > (int64_t)end;
}

/* Intra-TU dead code and unreferenced symbol stripping at -O / -Osize.
 * Runs after em_async_finish() and before em_unwind(), keeping all exported,
 * runtime-list, gate-expected, and non-weak private-external symbols alive. */
static bool em_dead_strip(EmModule *em) {
    if (!em || !em->cx || !em->cx->options || em->cx->options->optimize == ONE_LEVEL_NONE) return true;
    if (em->debug || em->dbg || em->cx->options->testable) return true;
    MeBuilder *me = em->me;
    if (!me || !me_ok(me) || me->moved || !me->nsyms) return true;
    const int text = em->cg->secs.text;
    const int data_const = em->cg->secs.data_const;
    MeSec *tsec = me_section(me, text);
    if (!tsec || !tsec->data || !tsec->len || (tsec->len & 3u)) return true;
    if (tsec->is_runtime_list || (tsec->flags & S_ATTR_NO_DEAD_STRIP)) return true;

    Arena *scratch = em->cx->scratch;
    uint32_t rcap = 0;
    for (uint32_t i = 0; i < em->ranges.count; ++i) {
        const EmRange *r = &em->ranges.items[i];
        if (r->section != text) continue;
        if (r->kind == EM_RANGE_DATA) return true;
        if (r->kind == EM_RANGE_CODE) rcap++;
    }
    if (!rcap) return true;

    DsRange *rs = ONE_NEW_N(scratch, DsRange, rcap);
    uint32_t nr = 0;
    for (uint32_t i = 0; i < em->ranges.count; ++i) {
        const EmRange *r = &em->ranges.items[i];
        if (r->section == text && r->kind == EM_RANGE_CODE) {
            if (r->start >= r->end || r->end > tsec->len || ((r->start | r->end) & 3u)) return true;
            rs[nr++] = (DsRange){.range_idx = i, .start = r->start, .end = r->end};
        }
    }
    qsort(rs, nr, sizeof(*rs), cmp_ds_range);
    for (uint32_t k = 1; k < nr; ++k) {
        if (rs[k].start < rs[k - 1u].end) return true;
    }

    /* Validate all text relocations and sort them by address for O(R log R) slicing. */
    DsRelIdx *trels = tsec->nrels ? ONE_NEW_N(scratch, DsRelIdx, (uint32_t)tsec->nrels) : NULL;
    uint32_t ntrels = (uint32_t)tsec->nrels;
    for (uint32_t i = 0; i < ntrels; ++i) {
        const struct relocation_info *rel = &tsec->rels[i];
        if (rel->r_length != 2 || (rel->r_address & 3) != 0 || !ds_text_reloc_ok(rel->r_type)) return true;
        if (!rel->r_extern && rel->r_type != ARM64_RELOC_ADDEND &&
            rel->r_symbolnum == (uint32_t)(text + 1))
            return true;
        trels[i] = (DsRelIdx){.addr = (uint32_t)rel->r_address, .idx = i};
    }
    if (ntrels > 1u) qsort(trels, ntrels, sizeof(*trels), cmp_ds_rel);
    {
        uint32_t cursor = 0;
        for (uint32_t k = 0; k < nr; ++k) {
            while (cursor < ntrels && trels[cursor].addr < rs[k].start) cursor++;
            rs[k].rel_begin = cursor;
            while (cursor < ntrels && trels[cursor].addr < rs[k].end) cursor++;
            rs[k].rel_end = cursor;
            /* Bail out if any un-relocated branch/adr leaves this range. */
            uint32_t rc = rs[k].rel_begin;
            for (uint32_t pc = rs[k].start; pc < rs[k].end; pc += 4u) {
                while (rc < rs[k].rel_end && trels[rc].addr < pc) rc++;
                if (rc < rs[k].rel_end && trels[rc].addr == pc) continue;
                uint32_t w;
                memcpy(&w, tsec->data + pc, 4);
                if (ds_word_branches_outside(w, pc, rs[k].start, rs[k].end)) return true;
            }
        }
    }

    /* Check that no non-text section holds a section-relative reloc into text, and build
     * a quick map from every text symbol to its owning code range. */
    for (int si = 0; si < me->nsecs; ++si) {
        if (si == text) continue;
        const MeSec *s = &me->secs[si];
        for (size_t i = 0; i < s->nrels; ++i) {
            const struct relocation_info *rel = &s->rels[i];
            if (!rel->r_extern && rel->r_type != ARM64_RELOC_ADDEND &&
                rel->r_symbolnum == (uint32_t)(text + 1))
                return true;
        }
    }

    const uint32_t nsyms = (uint32_t)me->nsyms;
    int32_t *sym_range = ONE_NEW_N(scratch, int32_t, nsyms);
    for (uint32_t s = 0; s < nsyms; ++s) {
        const MeSym *sy = &me->syms[s];
        if (sy->sec_idx == text) {
            if (sy->sec_off == tsec->len) {
                sym_range[s] = -2;
            } else {
                int k = find_ds_range(rs, nr, (uint32_t)sy->sec_off);
                if (k < 0) return true;
                sym_range[s] = k;
            }
        } else {
            sym_range[s] = -1;
        }
    }

    /* Track unreferenced weak private-external `_got.*` entries in __DATA,__const. */
    bool *has_dc_range = NULL;
    if (data_const >= 0 && data_const < me->nsecs) {
        const MeSec *dc = &me->secs[data_const];
        if (dc->data && dc->len && !dc->is_zerofill && !dc->is_runtime_list &&
            !(dc->flags & S_ATTR_NO_DEAD_STRIP)) {
            has_dc_range = ONE_NEW_N(scratch, bool, 1);
            *has_dc_range = false;
            for (uint32_t i = 0; i < em->ranges.count; ++i) {
                if (em->ranges.items[i].section == data_const) { *has_dc_range = true; break; }
            }
            if (*has_dc_range) has_dc_range = NULL;
        }
    }

    bool *sym_live = ONE_NEW_N(scratch, bool, nsyms);
    bool *range_live = ONE_NEW_N(scratch, bool, nr);
    uint32_t *work = ONE_NEW_N(scratch, uint32_t, nr);
    uint32_t whead = 0, wtail = 0;
    memset(sym_live, 0, sizeof(bool) * nsyms);
    memset(range_live, 0, sizeof(bool) * nr);

    /* Helper macro to mark a symbol (and its owning text range, if any) live. */
#define DS_MARK_SYM(idx_) do { \
        uint32_t _si = (uint32_t)(idx_); \
        if (_si < nsyms && !sym_live[_si]) { \
            sym_live[_si] = true; \
            int32_t _rk = sym_range[_si]; \
            if (_rk >= 0 && !range_live[_rk]) { \
                range_live[_rk] = true; \
                work[wtail++] = (uint32_t)_rk; \
            } \
        } \
    } while (0)

    /* Detect strippable weak private-external `_got.*` slots in data_const. */
    int32_t *dc_slot_sym = NULL;
    const MeSec *dc_sec = (has_dc_range && data_const >= 0 && data_const < me->nsecs) ? &me->secs[data_const] : NULL;
    if (dc_sec) {
        dc_slot_sym = ONE_NEW_N(scratch, int32_t, (dc_sec->len / 8u) + 1u);
        for (size_t i = 0; i <= dc_sec->len / 8u; ++i) dc_slot_sym[i] = -1;
        for (uint32_t s = 0; s < nsyms; ++s) {
            const MeSym *sy = &me->syms[s];
            if (sy->sec_idx == data_const && sy->is_ext && sy->is_private_ext && sy->is_weak_def &&
                !sy->is_kept && sy->name && strncmp(sy->name, "_got.", 5) == 0 &&
                (sy->sec_off & 7u) == 0 && sy->sec_off + 8u <= dc_sec->len) {
                dc_slot_sym[sy->sec_off / 8u] = (int32_t)s;
            }
        }
    }

    /* Seed root symbols. */
    for (uint32_t s = 0; s < nsyms; ++s) {
        const MeSym *sy = &me->syms[s];
        if (sy->sec_idx < 0) continue;
        if (sy->sec_idx == text) {
            if (me_is_kept(me, sy) || (sy->is_ext && !sy->is_weak_def) || sy->is_alt_entry)
                DS_MARK_SYM(s);
        } else if (dc_sec && sy->sec_idx == data_const && sy->sec_off + 8u <= dc_sec->len &&
                   (sy->sec_off & 7u) == 0 && dc_slot_sym[sy->sec_off / 8u] == (int32_t)s) {
            /* Strippable weak private-external `_got.*` stub: wait until referenced. */
        } else {
            DS_MARK_SYM(s);
        }
    }

    /* Also keep every symbol required by gate_expected(). */
    const GateSymbol *want = NULL;
    uint32_t want_count = 0;
    if (gate_expected(em->cx, &want, &want_count) && want) {
        for (uint32_t i = 0; i < want_count; ++i) {
            if (!want[i].symbol) continue;
            int si = me_find_sym(me, one_printf(scratch, "_%s", want[i].symbol));
            if (si >= 0) DS_MARK_SYM(si);
        }
    }

    /* Mark symbols referenced by non-text sections (excluding unreached `_got.*` relocs). */
    for (int si = 0; si < me->nsecs; ++si) {
        if (si == text) continue;
        const MeSec *s = &me->secs[si];
        for (size_t i = 0; i < s->nrels; ++i) {
            const struct relocation_info *rel = &s->rels[i];
            if (!rel->r_extern || rel->r_type == ARM64_RELOC_ADDEND) continue;
            if (dc_sec && si == data_const && (rel->r_address & 7) == 0 &&
                (size_t)rel->r_address + 8u <= dc_sec->len &&
                dc_slot_sym[(uint32_t)rel->r_address / 8u] >= 0) {
                continue;
            }
            DS_MARK_SYM(rel->r_symbolnum);
        }
    }

    /* Propagate reachability through live code ranges (and newly reached `_got.*` slots). */
    bool dc_changed = true;
    while (whead < wtail || dc_changed) {
        dc_changed = false;
        while (whead < wtail) {
            uint32_t k = work[whead++];
            for (uint32_t ri = rs[k].rel_begin; ri < rs[k].rel_end; ++ri) {
                const struct relocation_info *rel = &tsec->rels[trels[ri].idx];
                if (!rel->r_extern || rel->r_type == ARM64_RELOC_ADDEND) continue;
                DS_MARK_SYM(rel->r_symbolnum);
            }
        }
        if (dc_sec) {
            for (size_t i = 0; i < dc_sec->nrels; ++i) {
                const struct relocation_info *rel = &dc_sec->rels[i];
                if (!rel->r_extern || rel->r_type == ARM64_RELOC_ADDEND) continue;
                if ((rel->r_address & 7) != 0 || (size_t)rel->r_address + 8u > dc_sec->len) continue;
                int32_t gs = dc_slot_sym[(uint32_t)rel->r_address / 8u];
                if (gs >= 0 && sym_live[gs] && !sym_live[rel->r_symbolnum]) {
                    DS_MARK_SYM(rel->r_symbolnum);
                    dc_changed = true;
                }
            }
        }
    }
#undef DS_MARK_SYM

    /* Compact __TEXT,__text if any code range is dead. */
    uint32_t live_ranges = 0;
    for (uint32_t k = 0; k < nr; ++k) if (range_live[k]) live_ranges++;
    uint32_t old_text_len = (uint32_t)tsec->len;
    if (live_ranges < nr) {
        uint32_t cursor = 0;
        for (uint32_t k = 0; k < nr; ++k) {
            if (!range_live[k]) continue;
            rs[k].new_start = cursor;
            cursor += rs[k].end - rs[k].start;
        }
        uint8_t *new_data = cursor ? ONE_NEW_N(scratch, uint8_t, cursor) : NULL;
        for (uint32_t k = 0; k < nr; ++k) {
            if (!range_live[k]) continue;
            memcpy(new_data + rs[k].new_start, tsec->data + rs[k].start, rs[k].end - rs[k].start);
        }
        if (cursor) memcpy(tsec->data, new_data, cursor);
        tsec->len = cursor;

        /* Update all symbols defined in __text. */
        for (uint32_t s = 0; s < nsyms; ++s) {
            MeSym *sy = &me->syms[s];
            if (sy->sec_idx != text) continue;
            int32_t rk = sym_range[s];
            if (rk == -2) {
                sy->sec_off = cursor;
            } else if (rk >= 0 && range_live[rk]) {
                sy->sec_off = (size_t)rs[rk].new_start + (sy->sec_off - rs[rk].start);
            }
        }

        /* Rebuild relocations in __text keeping only live ranges, with shifted addresses. */
        uint32_t out_rels = 0;
        struct relocation_info *nrels = ntrels ? ONE_NEW_N(scratch, struct relocation_info, ntrels) : NULL;
        for (uint32_t k = 0; k < nr; ++k) {
            if (!range_live[k]) continue;
            int64_t shift = (int64_t)rs[k].new_start - (int64_t)rs[k].start;
            for (uint32_t ri = rs[k].rel_begin; ri < rs[k].rel_end; ++ri) {
                struct relocation_info rel = tsec->rels[trels[ri].idx];
                rel.r_address = (int32_t)((int64_t)rel.r_address + shift);
                nrels[out_rels++] = rel;
            }
        }
        if (out_rels) memcpy(tsec->rels, nrels, (size_t)out_rels * sizeof(*nrels));
        tsec->nrels = out_rels;

        /* Rebuild em->ranges: snapshot live text ranges before compacting non-text ranges in place. */
        EmRange *saved_text = ONE_NEW_N(scratch, EmRange, live_ranges ? live_ranges : 1u);
        uint32_t sti = 0;
        for (uint32_t k = 0; k < nr; ++k) {
            if (!range_live[k]) continue;
            EmRange r = em->ranges.items[rs[k].range_idx];
            uint32_t len = rs[k].end - rs[k].start;
            r.start = rs[k].new_start;
            r.end = rs[k].new_start + len;
            saved_text[sti++] = r;
        }
        uint32_t out_emr = 0;
        for (uint32_t i = 0; i < em->ranges.count; ++i) {
            EmRange r = em->ranges.items[i];
            if (r.section == text) continue;
            em->ranges.items[out_emr++] = r;
        }
        for (uint32_t i = 0; i < sti; ++i) {
            em->ranges.items[out_emr++] = saved_text[i];
        }
        em->ranges.count = out_emr;
        (void)old_text_len;
    }

    /* Drop unreferenced `_got.*` relocs and zero their 8-byte slots in __DATA,__const. */
    if (dc_sec) {
        MeSec *mdc = &me->secs[data_const];
        size_t out_dcr = 0;
        for (size_t i = 0; i < mdc->nrels; ++i) {
            struct relocation_info rel = mdc->rels[i];
            bool drop = false;
            if (rel.r_extern && rel.r_type != ARM64_RELOC_ADDEND &&
                (rel.r_address & 7) == 0 && (size_t)rel.r_address + 8u <= mdc->len) {
                int32_t gs = dc_slot_sym[(uint32_t)rel.r_address / 8u];
                if (gs >= 0 && !sym_live[gs]) {
                    drop = true;
                    memset(mdc->data + (uint32_t)rel.r_address, 0, 8);
                }
            }
            if (!drop) mdc->rels[out_dcr++] = rel;
        }
        mdc->nrels = out_dcr;
    }

    /* Mark every symbol still referenced by any remaining relocation as kept. */
    bool *sym_keep = ONE_NEW_N(scratch, bool, nsyms);
    for (uint32_t s = 0; s < nsyms; ++s) {
        const MeSym *sy = &me->syms[s];
        if (sy->sec_idx < 0) sym_keep[s] = sym_live[s];
        else if (sy->sec_idx == text) {
            int32_t rk = sym_range[s];
            sym_keep[s] = (rk == -2) ? sym_live[s] : (rk >= 0 && range_live[rk]);
        } else if (dc_sec && sy->sec_idx == data_const && sy->sec_off + 8u <= dc_sec->len &&
                   (sy->sec_off & 7u) == 0 && dc_slot_sym[sy->sec_off / 8u] == (int32_t)s) {
            sym_keep[s] = sym_live[s];
        } else {
            sym_keep[s] = true;
        }
    }
    for (int si = 0; si < me->nsecs; ++si) {
        const MeSec *s = &me->secs[si];
        for (size_t i = 0; i < s->nrels; ++i) {
            const struct relocation_info *rel = &s->rels[i];
            if (rel->r_extern && rel->r_symbolnum < nsyms)
                sym_keep[rel->r_symbolnum] = true;
        }
    }

    uint32_t kept = 0;
    for (uint32_t s = 0; s < nsyms; ++s) if (sym_keep[s]) kept++;
    if (kept < nsyms) {
        int32_t *remap = ONE_NEW_N(scratch, int32_t, nsyms);
        uint32_t dst = 0;
        for (uint32_t s = 0; s < nsyms; ++s) {
            if (sym_keep[s]) {
                remap[s] = (int32_t)dst;
                if (dst != s) me->syms[dst] = me->syms[s];
                dst++;
            } else {
                remap[s] = -1;
                free(me->syms[s].name);
            }
        }
        me->nsyms = dst;
        for (int si = 0; si < me->nsecs; ++si) {
            MeSec *s = &me->secs[si];
            for (size_t i = 0; i < s->nrels; ++i) {
                struct relocation_info *rel = &s->rels[i];
                if (rel->r_extern && rel->r_symbolnum < nsyms) {
                    rel->r_symbolnum = (uint32_t)remap[rel->r_symbolnum];
                }
            }
        }
        size_t out_td = 0;
        for (size_t i = 0; i < me->ntracked_defs; ++i) {
            int old_idx = me->tracked_defs[i];
            if (old_idx >= 0 && (uint32_t)old_idx < nsyms && remap[old_idx] >= 0)
                me->tracked_defs[out_td++] = remap[old_idx];
        }
        me->ntracked_defs = out_td;
        me_rehash(me, me->ht_cap);
        if (!me_ok(me)) return em_object_error(em->cx, me, one_no_loc());
    }
    return true;
}

bool em_finish(EmModule *em) {
    if (!em) return false;
    OneCx *cx = em->cx;
    if (em->body_open)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(),
                          "unfinished function body");
    if (!me_ok(em->me)) return em_object_error(cx, em->me, one_no_loc());
    if (em->rt && em->rt->error)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "%s", em->rt->error);
    if (!ev_emit_outlined(em)) return false;
    if (!em_emit_dyn_alloc_helpers(em)) return false;
    if (!em_link(em)) return false;
    if (em->debug && !em_debug_finish(em)) return false;
    if (!em_async_finish(em) || !em_dead_strip(em) || !em_unwind(em) || !reflection_version(em)) return false;
    if (em->cg->secs.proto >= 0 && em->cg->secs.proto < em->me->nsecs)
        em->me->secs[em->cg->secs.proto].flags |= S_ATTR_NO_DEAD_STRIP;
    /* Object checks and serialization belong to the driver, after draining requests. */
    return one_clean_since(cx, 0);
}
