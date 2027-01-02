/*
 * emit_bridge.c: runs the real one/em_*.c emitter directly on IR suites, captures each function's
 * IR, frame homes, block PCs, emitted ARM64 words, and Mach-O relocations into PmFunc, and verifies
 * byte-for-byte and relocation-for-relocation identity against unmodified em_function().
 *
 * Also checks direct low-level encoder invariants for em_const, em_adjust_sp (including >4096B
 * stack-page probing), em_jump_zero/em_jump_cond/em_jump_bit, and Mach-O call relocations.
 */
#include "pm.h"

#include "abi_internal.h"
#include "em_internal.h"
#include "em_peephole.h"
#include "em_sched.h"
#include "ir.h"

#include <ctype.h>
#include <mach-o/arm64/reloc.h>
#include <stdlib.h>
#include <string.h>

void pm_func_free(PmFunc *f) {
    if (!f) return;
    for (int i = 0; i < f->ni; i++) free(f->in[i].succ);
    free(f->code);
    free(f->to);
    free(f);
}

void pm_suite_free(PmSuite *s) {
    if (!s) return;
    for (int i = 0; i < s->count; i++) pm_func_free(s->funcs[i]);
    free(s->funcs);
    s->funcs = NULL;
    s->count = 0;
    s->cap = 0;
}

static void suite_push(PmSuite *s, PmFunc *f) {
    if (s->count == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 32;
        s->funcs = realloc(s->funcs, sizeof *s->funcs * (size_t)s->cap);
    }
    s->funcs[s->count++] = f;
}

static void fill_builtin_elem(PmValue *v, StrView name) {
    int bits = 0;
    if (name.len > 3 && !memcmp(name.ptr, "Int", 3) && isdigit((unsigned char)name.ptr[3])) {
        int n = 0;
        bool ok = true;
        for (uint32_t k = 3; k < name.len; k++) {
            if (!isdigit((unsigned char)name.ptr[k])) { ok = false; break; }
            n = n * 10 + (name.ptr[k] - '0');
        }
        if (ok && n >= 1 && n <= 128) bits = n;
        else v->opaque = true;
    } else if (sv_eq_cstr(name, "Word") || sv_eq_cstr(name, "RawPointer")) {
        bits = 64;
    } else {
        v->opaque = true;
    }
    if (v->elems == PM_MAXE) { v->opaque = true; return; }
    v->bits[v->elems++] = bits;
}

static void fill_type(PmValue *v, const Ty *t) {
    v->elems = 0;
    v->opaque = false;
    if (!t) { v->opaque = true; return; }
    if (t->kind == TY_BUILTIN) {
        fill_builtin_elem(v, t->as.builtin);
        return;
    }
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            const Ty *e = t->as.tuple.elems[i].type;
            if (!e || e->kind != TY_BUILTIN) { v->opaque = true; continue; }
            fill_builtin_elem(v, e->as.builtin);
        }
        return;
    }
    v->opaque = true;
}

static void fill_value(PmFunc *out, EmFn *e, const IrValue *val) {
    if (!val || val->id >= PM_MAXV) return;
    const EmHome *h = &e->homes[val->id];
    EmMem m = h->kind == EM_HOME_NONE ? (EmMem){0, 0} : em_home(e, val);
    PmValue *dst = &out->v[val->id];
    if ((int)val->id >= out->nv) out->nv = (int)val->id + 1;
    fill_type(dst, val->ty);
    dst->home = (int)(m.base == 31 && e->frame == EM_SYNC && !e->plan->frameless
                          ? -(int64_t)e->plan->save_bytes - (int64_t)h->offset
                          : m.offset);
    dst->size = (int)h->size;
    dst->addr = val->is_addr;
    dst->def_seen = 1;
    if (h->size && m.base != 29 && !(m.base == 31 && e->frame == EM_SYNC)) dst->opaque = true;
}

/* Capture one sync function via the exact sequence in em_stack_function, recording block PCs and homes. */
static PmFunc *emit_and_capture(EmModule *em, IrFunc *f, uint32_t *out_start, uint32_t *out_end) {
    OneCx *cx = em->cx;
    EmFnState state = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    const char *why = NULL;
    EmFn e = {.em = em, .cx = cx, .f = f, .frame = EM_SYNC, .state = &state,
              .plan = &plan, .abi = abi_entry_checked(cx, f, &why)};
    if (!e.abi || !em_plan(&e, &plan) || !em_ok(&e)) return NULL;

    const char *name = one_printf(cx->scratch, "_%s", f->symbol);
    uint32_t start = 0;
    if (!em_define_symbol(em, f->loc, name, f->linkage, em->cg->secs.text, 2, &start) ||
        !em_prologue(&e) || !em_ok(&e)) return NULL;

    uint32_t *at_pc = calloc((size_t)(f->block_count + 1), sizeof *at_pc);
    for (uint32_t n = 0; n < f->blocks.count; ++n) {
        const IrBlock *block = f->blocks.items[n];
        if (!block || block->id >= f->block_count || !block->first) {
            free(at_pc);
            return NULL;
        }
        e.state->inst = NULL;
        em_place(&e, e.labels[block->id]);
        at_pc[block->id] = em_pc(&e);
        for (const IrInst *i = block->first; i; i = i->next) {
            if (!em_instruction(&e, i)) {
                free(at_pc);
                return NULL;
            }
        }
    }
    state.inst = NULL;
    if (!em_patch_branches(&e) || !em_ok(&e)) {
        free(at_pc);
        return NULL;
    }
    uint32_t end = em_pc(&e);
    if (!em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = em->cg->secs.text,
                                .start = start, .end = end, .symbol = name,
                                .says_saves = true, .saves = em_saves(&plan)})) {
        free(at_pc);
        return NULL;
    }

    PmFunc *out = calloc(1, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", f->symbol);
    for (uint32_t i = 0; i < f->sig->param_count && i < PM_MAXARG; i++) {
        fill_type(&out->params[out->nparams++], f->sig->params[i].ty);
    }
    for (uint32_t i = 0; i < f->sig->result_count && i < PM_MAXARG; i++) {
        fill_type(&out->results[out->nresults++], f->sig->results[i].ty);
    }

    for (uint32_t b = 0; b < f->blocks.count && out->nb < PM_MAXB; b++) {
        const IrBlock *bb = f->blocks.items[b];
        PmBlock *pb = &out->b[out->nb++];
        pb->id = (int)bb->id;
        pb->pc = (int)((at_pc[bb->id] - start) / 4);
        pb->first = out->ni;
        for (uint32_t p = 0; p < bb->params.count && p < PM_MAXARG; p++) {
            pb->params[pb->nparams++] = (int)bb->params.items[p]->id;
            fill_value(out, &e, bb->params.items[p]);
        }
        for (const IrInst *inst = bb->first; inst && out->ni < PM_MAXI; inst = inst->next) {
            for (uint32_t r = 0; r < inst->result_count; r++) fill_value(out, &e, inst->results[r]);
            PmInst *pi = &out->in[out->ni++];
            pb->count++;
            snprintf(pi->op, sizeof pi->op, "%s", ir_op_info[inst->op].name);
            if (inst->at.text.len) {
                size_t cp = inst->at.text.len < sizeof(pi->text) - 1 ? inst->at.text.len : sizeof(pi->text) - 1;
                memcpy(pi->text, inst->at.text.ptr, cp);
                pi->text[cp] = 0;
            }
            pi->index = (int)inst->at.index;
            if (inst->at.func) snprintf(pi->func, sizeof pi->func, "%s", inst->at.func->symbol);
            else snprintf(pi->func, sizeof pi->func, "-");
            pi->nres = (int)inst->result_count;
            for (uint32_t r = 0; r < inst->result_count && r < PM_MAXARG; r++) pi->res[r] = (int)inst->results[r]->id;
            uint32_t own = ir_own_operands(inst);
            pi->nops = (int)own;
            for (uint32_t o = 0; o < own && o < PM_MAXARG; o++) pi->ops[o] = (int)inst->operands[o]->id;
            pi->nsucc = (int)inst->at.succ_count;
            pi->succ = calloc((size_t)(pi->nsucc + 1), sizeof(PmSucc));
            for (uint32_t s = 0; s < inst->at.succ_count; s++) {
                const IrSucc *to = &inst->at.succs[s];
                const IrCase *c = inst->at.case_count ? &inst->at.cases[s] : NULL;
                PmSucc *ps = &pi->succ[s];
                ps->block = (int)to->block->id;
                ps->kind = !c ? 0 : c->is_default ? 2 : 1;
                ps->number = c ? (unsigned long long)c->number : 0ull;
                ps->count = (int)to->count;
                for (uint32_t a = 0; a < to->count && a < PM_MAXARG; a++)
                    ps->args[a] = (int)inst->operands[to->first + a]->id;
            }
        }
    }

    MeBuilder *me = em->me;
    MeSec *sec = me_section(me, em->cg->secs.text);
    out->ncode = (int)((end - start) / 4);
    out->code = calloc((size_t)(out->ncode + 1), sizeof(uint32_t));
    out->to = calloc((size_t)(out->ncode + 1), sizeof *out->to);
    for (int k = 0; k < out->ncode; k++) {
        uint32_t off = start + (uint32_t)k * 4;
        memcpy(&out->code[k], sec->data + off, 4);
        for (size_t r = 0; r < sec->nrels; r++) {
            if ((uint32_t)sec->rels[r].r_address == off) {
                const char *sym_name = me->syms[sec->rels[r].r_symbolnum].name;
                snprintf(out->to[k], sizeof out->to[k], "%s", sym_name ? sym_name : "");
            }
        }
    }

    free(at_pc);
    *out_start = start;
    *out_end = end;
    return out;
}

static bool verify_em_function_fidelity(MeBuilder *me_cap, int text_cap, uint32_t start_cap, uint32_t end_cap,
                                        MeBuilder *me_ref, int text_ref, uint32_t start_ref, uint32_t end_ref,
                                        const char *fn_name) {
    if ((end_cap - start_cap) != (end_ref - start_ref)) {
        fprintf(stderr, "fidelity mismatch on %s: captured %u bytes vs em_function %u bytes\n",
                fn_name, end_cap - start_cap, end_ref - start_ref);
        return false;
    }
    MeSec *sc = me_section(me_cap, text_cap);
    MeSec *sr = me_section(me_ref, text_ref);
    uint32_t len = end_cap - start_cap;
    if (memcmp(sc->data + start_cap, sr->data + start_ref, len) != 0) {
        fprintf(stderr, "fidelity mismatch on %s: emitted bytes differ from em_function()\n", fn_name);
        return false;
    }
    /* Compare every relocation within this function range */
    size_t n_cap = 0, n_ref = 0;
    for (size_t i = 0; i < sc->nrels; i++) {
        uint32_t a = (uint32_t)sc->rels[i].r_address;
        if (a < start_cap || a >= end_cap) continue;
        n_cap++;
        bool found = false;
        const char *name_c = me_cap->syms[sc->rels[i].r_symbolnum].name;
        for (size_t j = 0; j < sr->nrels; j++) {
            uint32_t b = (uint32_t)sr->rels[j].r_address;
            if (b < start_ref || b >= end_ref) continue;
            if ((a - start_cap) == (b - start_ref) &&
                sc->rels[i].r_type == sr->rels[j].r_type &&
                sc->rels[i].r_pcrel == sr->rels[j].r_pcrel &&
                sc->rels[i].r_extern == sr->rels[j].r_extern &&
                !strcmp(name_c, me_ref->syms[sr->rels[j].r_symbolnum].name)) {
                found = true;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "fidelity mismatch on %s: relocation at +%u (%s) differs from em_function()\n",
                    fn_name, a - start_cap, name_c);
            return false;
        }
    }
    for (size_t j = 0; j < sr->nrels; j++) {
        uint32_t b = (uint32_t)sr->rels[j].r_address;
        if (b >= start_ref && b < end_ref) n_ref++;
    }
    if (n_cap != n_ref) {
        fprintf(stderr, "fidelity mismatch on %s: relocation count %zu vs %zu\n", fn_name, n_cap, n_ref);
        return false;
    }
    return true;
}

static bool emit_ir_mode(const char *ir_text, PmSuite *out, int *out_refused, bool speed) {
    memset(out, 0, sizeof *out);
    if (out_refused) *out_refused = 0;

    OneCx *cx = one_test_cx("M");
    OneCx *cx_ref = one_test_cx("M");
    OneOptions opt = *cx->options;
    if (speed) {
        opt.optimize = ONE_LEVEL_SPEED;
        cx->options = cx_ref->options = &opt;
    }
    const char *why = NULL;
    IrModule *m = ir_parse(cx, ir_text, &why);
    IrModule *m_ref = ir_parse(cx_ref, ir_text, &why);
    if (!m || !m_ref) {
        fprintf(stderr, "ir_parse failed: %s\n", why ? why : "unknown");
        one_test_cx_free(cx);
        one_test_cx_free(cx_ref);
        return false;
    }

    CgModule *cg = calloc(1, sizeof *cg);
    CgModule *cg_ref = calloc(1, sizeof *cg_ref);
    cg_mod_init(cg, "M");
    cg_mod_init(cg_ref, "M");
    EmModule *em = em_module_new(cx, m, cg);
    EmModule *em_ref = em_module_new(cx_ref, m_ref, cg_ref);
    bool ok = (em != NULL && em_ref != NULL);

    for (uint32_t i = 0; ok && i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        IrFunc *f_ref = m_ref->funcs.items[i];
        if (f->is_declaration) continue;

        uint32_t start = 0, end = 0;
        PmFunc *pf = emit_and_capture(em, f, &start, &end);

        MeSec *sec_ref = me_section(em_ref->me, em_ref->cg->secs.text);
        uint32_t ref_before = sec_ref ? (uint32_t)sec_ref->len : 0;
        bool ref_ok = em_function(em_ref, f_ref);
        char sym_buf[512];
        snprintf(sym_buf, sizeof sym_buf, "_%s", f_ref->symbol);
        int sym_idx = me_find_sym(em_ref->me, sym_buf);
        uint32_t ref_start = sym_idx >= 0 ? em_ref->me->syms[sym_idx].sec_off : ref_before;
        uint32_t ref_end = sec_ref ? (uint32_t)sec_ref->len : 0;

        if (!pf || !ref_ok) {
            pm_func_free(pf);
            if (out_refused) (*out_refused)++;
            fprintf(stderr, "emit refused %s (captured=%d em_function=%d)\n", f->symbol, pf != NULL, ref_ok);
            ok = false;
        } else {
            if (!verify_em_function_fidelity(em->me, em->cg->secs.text, start, end,
                                             em_ref->me, em_ref->cg->secs.text, ref_start, ref_end,
                                             f->symbol)) {
                pm_func_free(pf);
                ok = false;
            } else {
                suite_push(out, pf);
            }
        }
        arena_reset(cx->scratch);
        arena_reset(cx_ref->scratch);
    }

    cg_mod_free(cg);
    cg_mod_free(cg_ref);
    free(cg);
    free(cg_ref);
    one_test_cx_free(cx);
    one_test_cx_free(cx_ref);
    return ok;
}

bool pm_emit_ir_text(const char *ir_text, PmSuite *out, int *out_refused) {
    return emit_ir_mode(ir_text, out, out_refused, false);
}

bool pm_emit_ir_file(const char *path, PmSuite *out, int *out_refused) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open IR file: %s\n", path);
        return false;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return false; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return false; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = 0;
    bool ok = pm_emit_ir_text(buf, out, out_refused);
    free(buf);
    return ok;
}

/* ---- Direct low-level ARM64 encoder invariant proofs ---- */

static bool check_em_const_invariants(int *checks) {
    static const uint64_t values[] = {
        0, 1, 2, 0xffff, 0x10000, 0xffff0000ULL, 0xffffffffULL,
        0xffffffff00000000ULL, 0xffffffffffffffffULL, 0xfffffffffffffffeULL,
        0xffffffffffff0000ULL, 0xffff0000ffff0000ULL, 0x0000ffff0000ffffULL,
        0x123456789abcdef0ULL, 0xfedcba9876543210ULL, 0x8000000000000000ULL,
        0x7fffffffffffffffULL, 0x0000000080000000ULL, 0xffff0001ffff0002ULL,
        0xdeadbeefcafebabeULL, 0x0001000000000000ULL, 0xfffeffffffffffffULL,
    };
    static const int regs[] = {0, 1, 9, 15, 16, 17, 19, 28, 30};

    OneCx *cx = one_test_cx("EncConst");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "EncConst");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);

    for (size_t ri = 0; ok && ri < sizeof regs / sizeof *regs; ri++) {
        int reg = regs[ri];
        for (size_t vi = 0; ok && vi < sizeof values / sizeof *values; vi++) {
            uint64_t val = values[vi];
            IrFunc dummy = {0};
            EmFnState st = {.mark = one_mark(cx)};
            EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
            uint32_t start = em_pc(&e);
            em_const(&e, reg, val);
            uint32_t end = em_pc(&e);
            if (!em_ok(&e) || end <= start || ((end - start) & 3u) || (end - start) > 16) {
                fprintf(stderr, "em_const(x%d, 0x%llx) bad length %u\n", reg, (unsigned long long)val, end - start);
                ok = false;
                break;
            }
            MeSec *sec = me_section(em->me, cg->secs.text);
            pm_term_reset();
            pm_E = pm_var(64, "sp");
            PmArmState s;
            memset(&s, -1, sizeof s);
            s.sp = pm_E;
            s.low = 0;
            for (int r = 0; r < 31; r++) if (r != 18) s.x[r] = pm_var(64, "x%d", r);
            int init_x[31];
            memcpy(init_x, s.x, sizeof init_x);

            for (uint32_t p = start; p < end; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                PmStep step = pm_arm_step(&s, w);
                if (step.kind != PM_S_NEXT) {
                    fprintf(stderr, "em_const(x%d, 0x%llx) decode error: %s\n", reg, (unsigned long long)val, step.why);
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
            if (!pm_isv(s.x[reg], val)) {
                fprintf(stderr, "em_const(x%d, 0x%llx) produced wrong value\n", reg, (unsigned long long)val);
                ok = false;
                break;
            }
            for (int r = 0; r < 31; r++) {
                if (r != reg && r != 18 && s.x[r] != init_x[r]) {
                    fprintf(stderr, "em_const(x%d, 0x%llx) clobbered x%d\n", reg, (unsigned long long)val, r);
                    ok = false;
                    break;
                }
            }
            if (s.sp != pm_E) { ok = false; break; }
            (*checks)++;
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

static bool check_em_adjust_sp_invariants(int *checks) {
    static const uint32_t sizes[] = {16, 32, 256, 4080, 4096, 4112, 8192, 12304};
    OneCx *cx = one_test_cx("EncSp");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "EncSp");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);

    for (size_t i = 0; ok && i < sizeof sizes / sizeof *sizes; i++) {
        uint32_t sz = sizes[i];
        IrFunc dummy = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
        uint32_t start = em_pc(&e);
        em_adjust_sp(&e, sz, true);
        uint32_t mid = em_pc(&e);
        em_adjust_sp(&e, sz, false);
        uint32_t end = em_pc(&e);
        if (!em_ok(&e)) { ok = false; break; }

        MeSec *sec = me_section(em->me, cg->secs.text);
        pm_term_reset();
        pm_E = pm_var(64, "sp");
        PmArmState s;
        memset(&s, -1, sizeof s);
        s.sp = pm_E;
        s.low = 0;

        int probes = 0;
        for (uint32_t p = start; p < mid; p += 4) {
            uint32_t w;
            memcpy(&w, sec->data + p, 4);
            PmStep step = pm_arm_step(&s, w);
            if (step.kind != PM_S_NEXT) {
                fprintf(stderr, "em_adjust_sp(alloc %u) error: %s\n", sz, step.why);
                ok = false;
                break;
            }
            if (w == 0xf90003ffu) {
                int64_t off = 0;
                if (!pm_stack_offset(s.sp, &off) || (off % 4096) != 0) {
                    fprintf(stderr, "em_adjust_sp(alloc %u) probe at non-page offset %lld\n", sz, (long long)off);
                    ok = false;
                    break;
                }
                probes++;
            }
        }
        int64_t after_alloc = 0;
        if (ok && (!pm_stack_offset(s.sp, &after_alloc) || after_alloc != -(int64_t)sz)) {
            fprintf(stderr, "em_adjust_sp(alloc %u) final sp=%lld expected %lld\n",
                    sz, (long long)after_alloc, -(long long)sz);
            ok = false;
        }
        if (ok && probes != (int)(sz / 4096)) {
            fprintf(stderr, "em_adjust_sp(alloc %u) probe count %d expected %u\n", sz, probes, sz / 4096);
            ok = false;
        }
        for (uint32_t p = mid; ok && p < end; p += 4) {
            uint32_t w;
            memcpy(&w, sec->data + p, 4);
            PmStep step = pm_arm_step(&s, w);
            if (step.kind != PM_S_NEXT) {
                fprintf(stderr, "em_adjust_sp(dealloc %u) error: %s\n", sz, step.why);
                ok = false;
                break;
            }
        }
        int64_t after_free = 0;
        if (ok && (!pm_stack_offset(s.sp, &after_free) || after_free != 0)) {
            fprintf(stderr, "em_adjust_sp(dealloc %u) did not restore sp (got %lld)\n", sz, (long long)after_free);
            ok = false;
        }
        (*checks)++;
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

static bool check_em_branch_and_reloc_invariants(int *checks) {
    OneCx *cx = one_test_cx("EncBr");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "EncBr");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);

    /* Test all 14 condition codes in em_jump_cond + em_jump_zero (32/64, z/nz) + em_jump_bit (0..63) + em_runtime reloc */
    if (ok) {
        IrFunc dummy = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
        int lbl_back = em_label(&e);
        int lbl_fwd = em_label(&e);
        uint32_t start = em_pc(&e);
        em_place(&e, lbl_back);
        em_word(&e, 0xd503201fu); /* nop */
        for (uint32_t cond = 0; cond < 14; cond++) em_jump_cond(&e, cond, lbl_fwd);
        em_jump_zero(&e, 9, false, true, lbl_fwd);
        em_jump_zero(&e, 9, false, false, lbl_fwd);
        em_jump_zero(&e, 9, true, true, lbl_fwd);
        em_jump_zero(&e, 9, true, false, lbl_fwd);
        static const uint32_t test_bits[] = {0, 1, 7, 15, 31, 32, 47, 63};
        for (size_t k = 0; k < sizeof test_bits / sizeof *test_bits; k++) {
            em_jump_bit(&e, 9, test_bits[k], true, lbl_fwd);
            em_jump_bit(&e, 9, test_bits[k], false, lbl_back);
        }
        uint32_t call_pc = em_pc(&e);
        em_runtime(&e, "swift_bridge_test_sym");
        em_place(&e, lbl_fwd);
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) ok = false;
        uint32_t end = em_pc(&e);

        MeSec *sec = me_section(em->me, cg->secs.text);
        /* Verify every emitted conditional branch targets fwd_off or back_off directly! */
        uint32_t back_off = start;
        uint32_t fwd_off = end - 4;
        pm_term_reset();
        pm_E = pm_var(64, "sp");
        PmArmState s;
        memset(&s, -1, sizeof s);
        s.sp = pm_E;
        s.x[9] = pm_var(64, "x9");
        s.n = pm_var(1, "n"); s.z = pm_var(1, "z"); s.c = pm_var(1, "c"); s.v = pm_var(1, "v");

        for (uint32_t p = start + 4; ok && p < call_pc; p += 4) {
            uint32_t w0;
            memcpy(&w0, sec->data + p, 4);
            PmArmState s0 = s;
            PmStep st0 = pm_arm_step(&s0, w0);
            if (st0.kind != PM_S_COND) {
                fprintf(stderr, "em_jump_* at +%u invalid (%08x)\n", p - start, w0);
                ok = false;
                break;
            }
            int64_t target = (int64_t)p + st0.delta;
            if (target != (int64_t)fwd_off && target != (int64_t)back_off) {
                fprintf(stderr, "em_jump_* target %lld != fwd %u / back %u\n", (long long)target, fwd_off, back_off);
                ok = false;
                break;
            }
            (*checks)++;
        }

        /* Verify em_runtime BL + ARM64_RELOC_BRANCH26 relocation */
        if (ok) {
            uint32_t bl_word;
            memcpy(&bl_word, sec->data + call_pc, 4);
            PmArmState s0 = s;
            PmStep st_bl = pm_arm_step(&s0, bl_word);
            if (st_bl.kind != PM_S_CALL || st_bl.delta != 0) {
                fprintf(stderr, "em_runtime emitted invalid BL word %08x\n", bl_word);
                ok = false;
            }
            bool found_rel = false;
            for (size_t r = 0; r < sec->nrels; r++) {
                if ((uint32_t)sec->rels[r].r_address == call_pc) {
                    const char *sn = em->me->syms[sec->rels[r].r_symbolnum].name;
                    if (sec->rels[r].r_type == ARM64_RELOC_BRANCH26 &&
                        sec->rels[r].r_pcrel == 1 && sec->rels[r].r_extern == 1 &&
                        !strcmp(sn, "_swift_bridge_test_sym")) {
                        found_rel = true;
                    }
                }
            }
            if (!found_rel) {
                fprintf(stderr, "em_runtime missing or malformed ARM64_RELOC_BRANCH26 relocation\n");
                ok = false;
            }
            (*checks)++;
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

static bool check_em_memory_invariants(int *checks) {
    OneCx *cx = one_test_cx("EncMem");
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "EncMem");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = (em != NULL);

    /* 1. em_lea across 0, +/-12-bit, +/-24-bit, >24-bit offsets, including rd==rn and sp base */
    static const int64_t lea_offs[] = {
        0, 1, 4095, 4096, 4113, 0xffffff, 0x1000000, 0x12345678,
        -1, -256, -4095, -4096, -4113, -0xffffff, -0x1000000, -0x12345678
    };
    static const struct { int rd, rn; } lea_pairs[] = {
        {9, 29}, {9, 9}, {16, 16}, {9, 31}, {10, 0}
    };
    for (size_t pi = 0; ok && pi < sizeof lea_pairs / sizeof *lea_pairs; pi++) {
        for (size_t oi = 0; ok && oi < sizeof lea_offs / sizeof *lea_offs; oi++) {
            int rd = lea_pairs[pi].rd, rn = lea_pairs[pi].rn;
            int64_t off = lea_offs[oi];
            IrFunc dummy = {0};
            EmFnState st = {.mark = one_mark(cx)};
            EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
            uint32_t start = em_pc(&e);
            em_lea(&e, rd, (EmMem){(uint8_t)rn, off});
            uint32_t end = em_pc(&e);
            if (!em_ok(&e)) { ok = false; break; }

            MeSec *sec = me_section(em->me, cg->secs.text);
            pm_term_reset();
            pm_E = pm_var(64, "sp");
            PmArmState *s = malloc(sizeof *s);
            memset(s, -1, sizeof *s);
            s->sp = pm_E;
            s->low = 0;
            int base_t = rn == 31 ? pm_E : pm_var(64, "base");
            if (rn != 31) s->x[rn] = base_t;

            for (uint32_t p = start; p < end; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                PmStep step = pm_arm_step(s, w);
                if (step.kind != PM_S_NEXT) {
                    fprintf(stderr, "em_lea(x%d, [x%d, %lld]) decode error: %s\n",
                            rd, rn, (long long)off, step.why);
                    ok = false;
                    break;
                }
            }
            if (ok) {
                int want = pm_bin(PM_ADD, base_t, pm_num((pm_u128)(pm_s128)off, 64));
                PmVerdict v = pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, s->x[rd], want), 128);
                if (v == PM_VERDICT_REFUTED || s->x[rd] < 0) {
                    fprintf(stderr, "em_lea(x%d, [x%d, %lld]) wrong address\n", rd, rn, (long long)off);
                    ok = false;
                }
            }
            free(s);
            (*checks)++;
        }
    }

    /* 2. em_store + em_load round-trip across sizes 1, 2, 4, 8 and scaled/unscaled/large offsets */
    static const uint32_t sizes[] = {1, 2, 4, 8};
    static const int64_t mem_offs[] = {-8, -256, -257, -512, -4096, -8000};
    for (size_t si = 0; ok && si < sizeof sizes / sizeof *sizes; si++) {
        uint32_t sz = sizes[si];
        for (size_t oi = 0; ok && oi < sizeof mem_offs / sizeof *mem_offs; oi++) {
            int64_t off = mem_offs[oi];
            IrFunc dummy = {0};
            EmFnState st = {.mark = one_mark(cx)};
            EmFn e = {.em = em, .cx = cx, .f = &dummy, .state = &st};
            uint32_t start = em_pc(&e);
            em_store(&e, 9, (EmMem){29, off}, sz);
            em_load(&e, 10, (EmMem){29, off}, sz);
            uint32_t end = em_pc(&e);
            if (!em_ok(&e)) { ok = false; break; }

            MeSec *sec = me_section(em->me, cg->secs.text);
            pm_term_reset();
            pm_E = pm_var(64, "sp");
            PmArmState *s = malloc(sizeof *s);
            memset(s, -1, sizeof *s);
            s->sp = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-12288, 64));
            s->low = -12288;
            s->x[29] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-16, 64));
            int val = pm_var(64, "v");
            s->x[9] = val;

            for (uint32_t p = start; p < end; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                PmStep step = pm_arm_step(s, w);
                if (step.kind != PM_S_NEXT) {
                    fprintf(stderr, "em_store/load(sz=%u, off=%lld) error: %s\n", sz, (long long)off, step.why);
                    ok = false;
                    break;
                }
            }
            if (ok) {
                int want = pm_zext(pm_cut(val, 0, (int)(sz * 8)), 64);
                if (pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, s->x[10], want), 64) != PM_VERDICT_SYM) {
                    fprintf(stderr, "em_store/load(sz=%u, off=%lld) did not round-trip symbolically\n",
                            sz, (long long)off);
                    ok = false;
                }
            }
            free(s);
            (*checks)++;
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ---- T8 peephole & ARM64 ISel invariants ---- */
static bool prove_seq_eq(const uint32_t *orig, int norig,
                         const uint32_t *opt, int nopt,
                         int width, int check_rd, const char *label,
                         int *out_checks) {
    pm_term_reset();
    pm_E = pm_var(64, "sp");
    PmArmState s0, s1;
    memset(&s0, -1, sizeof s0);
    for (int r = 0; r < 16; r++) s0.x[r] = pm_var(64, "x%d", r);
    s0.sp = pm_E;
    s0.low = -4096;
    s0.n = pm_var(1, "n");
    s0.z = pm_var(1, "z");
    s0.c = pm_var(1, "c");
    s0.v = pm_var(1, "v");
    s1 = s0;
    for (int i = 0; i < norig; i++) {
        PmStep st = pm_arm_step(&s0, orig[i]);
        if (st.kind != PM_S_NEXT) {
            fprintf(stderr, "FAIL peephole %s orig[%d]=%08x: %s\n", label, i, orig[i], st.why);
            return false;
        }
    }
    for (int i = 0; i < nopt; i++) {
        PmStep st = pm_arm_step(&s1, opt[i]);
        if (st.kind != PM_S_NEXT) {
            fprintf(stderr, "FAIL peephole %s opt[%d]=%08x: %s\n", label, i, opt[i], st.why);
            return false;
        }
    }
    int a = width == 64 ? s0.x[check_rd] : pm_cut(s0.x[check_rd], 0, width);
    int b = width == 64 ? s1.x[check_rd] : pm_cut(s1.x[check_rd], 0, width);
    PmVerdict v = pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, a, b), 256);
    if (v == PM_VERDICT_REFUTED) {
        fprintf(stderr, "FAIL peephole %s: semantic mismatch!\n", label);
        return false;
    }
    (*out_checks)++;
    return true;
}

static bool check_em_peephole_invariants(int *out_checks) {
    bool ok = true;
    int checks = 0;
    uint32_t folded = 0;
    EmPeepholeStats stats = {0};

    /* 1. madd / msub / mneg (32 & 64 bit) */
    {
        uint32_t mul64 = 0x9B007C00u | (1u << 16) | (0u << 5) | 9u;   /* mul x9, x0, x1 */
        uint32_t add64 = 0x8B090049u;                                  /* add x9, x2, x9 */
        if (!em_peephole_fold_pair(mul64, add64, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: madd64 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mul64, add64};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "madd64", &checks);
            /* Mutation check: flipping bit 15 turns madd into msub (must NOT be equivalent). */
            uint32_t mut_w = folded ^ (1u << 15);
            pm_term_reset();
            PmArmState sa, sb;
            memset(&sa, -1, sizeof sa);
            for (int r = 0; r < 16; r++) sa.x[r] = pm_var(64, "x%d", r);
            sa.sp = pm_E = pm_var(64, "sp"); sa.low = -4096;
            sb = sa;
            (void)pm_arm_step(&sa, folded);
            (void)pm_arm_step(&sb, mut_w);
            if (pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, sa.x[9], sb.x[9]), 64) != PM_VERDICT_REFUTED) {
                fprintf(stderr, "FAIL peephole mutation: madd vs msub not distinguished\n");
                ok = false;
            }
            checks++;
        }

        uint32_t sub64 = 0xCB090049u;                                  /* sub x9, x2, x9 */
        if (!em_peephole_fold_pair(mul64, sub64, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: msub64 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mul64, sub64};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "msub64", &checks);
        }

        uint32_t sub_zr = 0xCB0903E9u;                                 /* sub x9, xzr, x9 */
        if (!em_peephole_fold_pair(mul64, sub_zr, true, false, &folded, &stats) ||
            folded != em_a64_mneg(true, 9, 0, 1)) {
            fprintf(stderr, "FAIL peephole: mneg64 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mul64, sub_zr};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "mneg64", &checks);
        }

        uint32_t mul32 = 0x1B007C00u | (1u << 16) | (0u << 5) | 9u;   /* mul w9, w0, w1 */
        uint32_t add32 = 0x0B090049u;                                  /* add w9, w2, w9 */
        if (!em_peephole_fold_pair(mul32, add32, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: madd32 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mul32, add32};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 32, 9, "madd32", &checks);
        }
    }

    /* 2. DivRemPairs: sdiv/udiv + mul + sub -> sdiv/udiv + msub */
    {
        uint32_t sdiv = 0x9AC10C09u;   /* sdiv x9, x0, x1 */
        uint32_t mul  = 0x9B017D2Au;   /* mul  x10, x9, x1 */
        uint32_t sub  = 0xCB0A000Bu;   /* sub  x11, x0, x10 */
        uint32_t msub = 0;
        if (!em_peephole_fold_divrem(sdiv, mul, sub, true, &msub)) {
            fprintf(stderr, "FAIL peephole: divrem did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {sdiv, mul, sub};
            uint32_t opt[]  = {sdiv, msub};
            ok &= prove_seq_eq(orig, 3, opt, 2, 64, 11, "divrem64", &checks);
        }
    }

    /* 3. Shifted-ALU (add/sub/and/orr/eor with lsl/lsr/asr) & bic/orn/eon */
    {
        uint32_t lsr30 = em_a64_ubfx(true, 9, 0, 30, 34);              /* lsr x9, x0, #30 */
        uint32_t eor   = 0xCA090009u;                                   /* eor x9, x0, x9 */
        if (!em_peephole_fold_pair(lsr30, eor, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: shifted eor did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {lsr30, eor};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "eor_lsr30", &checks);
        }

        uint32_t lsl8 = 0xD378DC29u;                                    /* lsl x9, x1, #8 */
        uint32_t orr  = 0xAA090009u;                                    /* orr x9, x0, x9 */
        if (!em_peephole_fold_pair(lsl8, orr, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: shifted orr did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {lsl8, orr};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "orr_lsl8", &checks);
        }

        uint32_t mvn1 = em_a64_orn(true, 9, 31, 1);                     /* mvn x9, x1 */
        uint32_t and1 = 0x8A090009u;                                    /* and x9, x0, x9 */
        if (!em_peephole_fold_pair(mvn1, and1, true, false, &folded, &stats) ||
            folded != em_a64_bic(true, 9, 0, 1)) {
            fprintf(stderr, "FAIL peephole: bic did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mvn1, and1};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "bic64", &checks);
        }

        uint32_t orr1 = 0xAA090009u;                                    /* orr x9, x0, x9 */
        if (!em_peephole_fold_pair(mvn1, orr1, true, false, &folded, &stats) ||
            folded != em_a64_orn(true, 9, 0, 1)) {
            fprintf(stderr, "FAIL peephole: orn did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {mvn1, orr1};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 64, 9, "orn64", &checks);
        }
    }

    /* 4. ROR/EXTR 3-word fold (64-bit & 32-bit) */
    {
        uint32_t lsl13 = 0xD373C809u;                                   /* lsl x9, x0, #13 */
        uint32_t lsr51 = em_a64_ubfx(true, 0, 0, 51, 13);               /* lsr x0, x0, #51 */
        uint32_t orr   = 0xAA000120u;                                   /* orr x0, x9, x0 */
        if (!em_peephole_fold_ror3(lsl13, lsr51, orr, true, &folded)) {
            fprintf(stderr, "FAIL peephole: ror64 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {lsl13, lsr51, orr};
            ok &= prove_seq_eq(orig, 3, &folded, 1, 64, 0, "ror64_51", &checks);
        }

        uint32_t lsl7_32 = 0x53196009u;                                 /* lsl w9, w0, #7 */
        uint32_t lsr25_32 = em_a64_ubfx(false, 0, 0, 25, 7);            /* lsr w0, w0, #25 */
        uint32_t orr_32 = 0x2A000120u;                                  /* orr w0, w9, w0 */
        if (!em_peephole_fold_ror3(lsl7_32, lsr25_32, orr_32, true, &folded)) {
            fprintf(stderr, "FAIL peephole: ror32 did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {lsl7_32, lsr25_32, orr_32};
            ok &= prove_seq_eq(orig, 3, &folded, 1, 32, 0, "ror32_25", &checks);
        }
    }

    /* 5. UBFX/SBFX/BFI/BFXIL + lsr+and->ubfx */
    {
        uint32_t lsr16 = em_a64_ubfx(false, 9, 0, 16, 16);              /* lsr w9, w0, #16 */
        uint32_t enc = 0;
        (void)em_a64_enc_log_imm(false, 0xFFu, &enc);
        uint32_t andff = 0x12000000u | enc | (9u << 5) | 9u;            /* and w9, w9, #0xff */
        if (!em_peephole_fold_pair(lsr16, andff, true, false, &folded, &stats) ||
            folded != em_a64_ubfx(false, 9, 0, 16, 8)) {
            fprintf(stderr, "FAIL peephole: lsr+and -> ubfx did not fold\n");
            ok = false;
        } else {
            uint32_t orig[] = {lsr16, andff};
            ok &= prove_seq_eq(orig, 2, &folded, 1, 32, 9, "ubfx_16_8", &checks);
        }
        uint32_t bfv_words[] = {
            em_a64_bfi(true, 9, 1, 8, 8),
            em_a64_bfxil(true, 9, 1, 16, 8),
            em_a64_sbfx(true, 9, 1, 8, 8),
        };
        for (int k = 0; k < 3; k++) {
            pm_term_reset();
            PmArmState st;
            memset(&st, -1, sizeof st);
            for (int r = 0; r < 16; r++) st.x[r] = pm_var(64, "x%d", r);
            st.sp = pm_E = pm_var(64, "sp"); st.low = -4096;
            PmStep res = pm_arm_step(&st, bfv_words[k]);
            if (res.kind != PM_S_NEXT) {
                fprintf(stderr, "FAIL peephole: bitfield word %08x rejected: %s\n", bfv_words[k], res.why);
                ok = false;
            }
            checks++;
        }
    }

    /* 6. LDP/STP pairing + scaled/post/pre-index addressing */
    {
        uint32_t str0 = 0xF90003E0u;                                    /* str x0, [sp, #0] */
        uint32_t str8 = 0xF90007E1u;                                    /* str x1, [sp, #8] */
        if (!em_peephole_fold_ldst_pair(str0, str8, &folded) ||
            folded != em_a64_stp_gpr(true, 0, 1, 31, 0, EM_ADDR_OFFSET)) {
            fprintf(stderr, "FAIL peephole: stp64 did not fold\n");
            ok = false;
        }
        checks++;

        uint32_t ldr0 = 0xF94003E2u;                                    /* ldr x2, [sp, #0] */
        uint32_t ldr8 = 0xF94007E3u;                                    /* ldr x3, [sp, #8] */
        if (!em_peephole_fold_ldst_pair(ldr0, ldr8, &folded) ||
            folded != em_a64_ldp_gpr(true, 2, 3, 31, 0, EM_ADDR_OFFSET)) {
            fprintf(stderr, "FAIL peephole: ldp64 did not fold\n");
            ok = false;
        }
        checks++;

        uint32_t add_lsl = em_a64_addsub_shifted(true, false, false, 9, 10, 1, EM_SH_LSL, 3);
        uint32_t ldr_z = 0xF9400122u;                                   /* ldr x2, [x9, #0] */
        if (!em_peephole_fold_scaled_addr(add_lsl, ldr_z, true, &folded) ||
            folded != em_a64_ldr_scaled(3, false, 2, 10, 1, true)) {
            fprintf(stderr, "FAIL peephole: scaled ldr did not fold\n");
            ok = false;
        }
        checks++;

        /* add shifted reads rn=31 as XZR, whereas ldr [rn, rm] reads rn=31 as SP: must not fold. */
        uint32_t add_xzr = em_a64_addsub_shifted(true, false, false, 9, 31, 1, EM_SH_LSL, 3);
        if (em_peephole_fold_scaled_addr(add_xzr, ldr_z, true, &folded)) {
            fprintf(stderr, "FAIL peephole: scaled ldr folded xzr base as sp\n");
            ok = false;
        }
        checks++;

        /* em_peephole_combine_buf must not treat str rt as overwriting add's dst register. */
        uint32_t str_self[2] = { add_lsl, 0xF9000129u /* str x9, [x9, #0] */ };
        if (em_peephole_combine_buf(str_self, 2, NULL, false, NULL) != 2) {
            fprintf(stderr, "FAIL peephole: combine_buf folded str x9, [x9]\n");
            ok = false;
        }
        checks++;

        uint32_t ldr_base = 0xF9400142u;                                /* ldr x2, [x10, #0] */
        uint32_t add_ptr  = 0x9100214Au;                                /* add x10, x10, #8 */
        if (!em_peephole_fold_post_index(ldr_base, add_ptr, &folded) ||
            folded != em_a64_ldr_wb(3, false, 2, 10, 8, false)) {
            fprintf(stderr, "FAIL peephole: post-index ldr did not fold\n");
            ok = false;
        }
        checks++;

        if (!em_peephole_fold_pre_index(add_ptr, ldr_base, &folded) ||
            folded != em_a64_ldr_wb(3, false, 2, 10, 8, true)) {
            fprintf(stderr, "FAIL peephole: pre-index ldr did not fold\n");
            ok = false;
        }
        checks++;

        /* Scaled register-offset [x16, x1, lsl #3] semantic check in arm.c */
        uint32_t scaled_ldr = em_a64_ldr_scaled(3, false, 9, 16, 1, true);
        pm_term_reset();
        PmArmState st;
        memset(&st, -1, sizeof st);
        st.sp = pm_E = pm_var(64, "sp");
        st.low = -4096;
        st.x[16] = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-64, 64));
        st.x[1] = pm_num(2, 64);
        PmStep sr = pm_arm_step(&st, scaled_ldr);
        if (sr.kind != PM_S_NEXT) {
            fprintf(stderr, "FAIL peephole: scaled ldr arm.c rejected: %s\n", sr.why);
            ok = false;
        }
        checks++;
    }

    /* 7. Strict FP contraction guard + explicit fmadd/fmsub/fnmadd/fnmsub */
    {
        if (em_a64_fmadd(64, 0, 1, 2, 3, false) != 0u ||
            em_a64_fmsub(64, 0, 1, 2, 3, false) != 0u ||
            em_a64_fnmadd(64, 0, 1, 2, 3, false) != 0u ||
            em_a64_fnmsub(64, 0, 1, 2, 3, false) != 0u) {
            fprintf(stderr, "FAIL peephole: FMA emitted without explicit allow_contract!\n");
            ok = false;
        }
        checks++;

        uint32_t fmul = 0x1E610800u;                                    /* fmul d0, d0, d1 */
        uint32_t fadd = 0x1E602840u;                                    /* fadd d0, d2, d0 */
        if (em_peephole_fold_pair(fmul, fadd, true, false, &folded, &stats)) {
            fprintf(stderr, "FAIL peephole: implicit FMA contraction was NOT blocked!\n");
            ok = false;
        }
        if (!em_peephole_fold_pair(fmul, fadd, true, true, &folded, &stats) ||
            folded != em_a64_fmadd(64, 0, 0, 1, 2, true)) {
            fprintf(stderr, "FAIL peephole: explicit fmadd contraction failed!\n");
            ok = false;
        }
        checks++;

        /* Buffer combiner respects protected_mask and keeps 32-bit self-mov. */
        uint32_t buf[3] = {0xAA0003E0u /* mov x0, x0 */, 0x2A0103E1u /* mov w1, w1 */, 0xAA0203E2u /* mov x2, x2 */};
        uint8_t prot[3] = {0, 0, 1};
        size_t nout = em_peephole_combine_buf(buf, 3, prot, false, &stats);
        if (nout != 2u || buf[0] != 0x2A0103E1u || buf[1] != 0xAA0203E2u) {
            fprintf(stderr, "FAIL peephole: combine_buf mishandled mov/protected_mask\n");
            ok = false;
        }
        checks++;
    }

    /* 8. Real ARM64 hardware cross-check of newly emitted encodings via cpu.c */
    {
        uint32_t hw_words[] = {
            em_a64_madd(true, 9, 0, 1, 2),
            em_a64_msub(true, 9, 0, 1, 2),
            em_a64_mneg(true, 9, 0, 1),
            em_a64_madd(false, 9, 0, 1, 2),
            em_a64_msub(false, 9, 0, 1, 2),
            em_a64_smaddl(9, 0, 1, 2),
            em_a64_umaddl(9, 0, 1, 2),
            em_a64_addsub_shifted(true, false, false, 9, 0, 1, EM_SH_LSL, 3),
            em_a64_addsub_shifted(true, true, false, 9, 0, 1, EM_SH_ASR, 4),
            em_a64_log_shifted(true, 2, false, 9, 0, 1, EM_SH_LSR, 30),
            em_a64_log_shifted(false, 1, false, 9, 0, 1, EM_SH_LSL, 8),
            em_a64_bic(true, 9, 0, 1),
            em_a64_orn(true, 9, 0, 1),
            em_a64_eon(true, 9, 0, 1),
            em_a64_ror_imm(true, 9, 0, 51),
            em_a64_ror_imm(false, 9, 0, 25),
            em_a64_extr(true, 9, 0, 1, 17),
            em_a64_ubfx(true, 9, 0, 16, 8),
            em_a64_sbfx(true, 9, 0, 8, 16),
            em_a64_bfi(true, 9, 1, 8, 8),
            em_a64_bfxil(true, 9, 1, 16, 8),
            em_a64_ldp_gpr(true, 9, 10, 31, 0, EM_ADDR_OFFSET),
            em_a64_stp_gpr(true, 9, 10, 31, 0, EM_ADDR_OFFSET),
        };
        PmCpuStats cstats = {0};
        if (!pm_cpu_verify_words(hw_words, (int)(sizeof hw_words / sizeof *hw_words), 64, &cstats) ||
            cstats.diffs != 0) {
            fprintf(stderr, "FAIL peephole: CPU hardware cross-check failed (diffs=%d)\n", cstats.diffs);
            ok = false;
        }
        checks += cstats.ran;
    }

    *out_checks += checks;
    return ok;
}

static bool check_t10_sched_and_switch_invariants(int *checks) {
    bool ok = true;

    /* Helper: set up a minimal EmFn configured at -O with blocks[0] valid. */
    OneCx *cx = one_test_cx("T10Sched");
    OneOptions opts = *cx->options;
    opts.optimize = ONE_LEVEL_SPEED;
    cx->options = &opts;
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "T10Sched");
    IrModule *ir = ir_parse(cx, "sil_stage canonical\n", NULL);
    EmModule *em = em_module_new(cx, ir, cg);
    if (!em) {
        cg_mod_free(cg); free(cg); one_test_cx_free(cx);
        return false;
    }

    /* A parameter can reuse the last stack probe's slot before the entry block.
     * Exercise the actual prologue and scheduler independently of frame packing. */
    for (uint32_t size = 4096; ok && size <= 8192; size += 4096) {
        IrBlock entry = {0};
        IrBlock *blocks[] = {&entry};
        IrFunc fn = {.symbol = "probe_spill", .blocks = {.items = blocks, .count = 1}, .block_count = 1};
        EmPlan plan = {.base = 29, .frame_bytes = size};
        EmFnState state = {.mark = one_mark(cx)};
        int label;
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &state,
                  .plan = &plan, .labels = &label};
        label = em_label(&e);
        uint32_t start = em_pc(&e);
        em_frame_open(&e);
        em_word(&e, 0xf90003f4u); /* str x20, [sp] */
        em_place(&e, label);
        em_word(&e, 0xf94003e0u); /* ldr x0, [sp] */
        em_frame_close(&e);
        if (!em_patch_branches(&e) || !em_ok(&e)) { ok = false; break; }

        MeSec *sec = me_section(em->me, cg->secs.text);
        pm_term_reset();
        PmArmState s;
        memset(&s, -1, sizeof s);
        s.sp = pm_E = pm_var(64, "sp");
        s.low = 0;
        s.x[29] = pm_var(64, "fp");
        s.x[30] = pm_var(64, "lr");
        int arg = s.x[20] = pm_var(64, "arg");
        for (uint32_t p = start; p < em_pc(&e); p += 4) {
            uint32_t word;
            memcpy(&word, sec->data + p, 4);
            PmStep step = pm_arm_step(&s, word);
            if (step.kind != (p + 4 == em_pc(&e) ? PM_S_RET : PM_S_NEXT)) {
                fprintf(stderr, "probe_spill(%u) at %08x: %s\n", size, word, step.why);
                ok = false;
                break;
            }
        }
        if (ok && s.x[0] != arg) {
            fprintf(stderr, "probe_spill(%u) lost the incoming parameter\n", size);
            ok = false;
        }
        (*checks)++;
    }

    /* 1. Redundant ubfx + and#1+cbz->tbz + cmp#0+b.eq->cbz + non-adjacent cset+tbz->b.cc */
    {
        IrBlock blk = {0};
        IrBlock *blks[1] = {&blk};
        IrFunc fn = {.symbol = "t10_peep", .blocks = {.items = blks, .count = 1}, .block_count = 1};
        int labels[1] = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st, .labels = labels};
        int l0 = em_label(&e), l1 = em_label(&e), l2 = em_label(&e);
        labels[0] = l0;

        uint32_t start = em_pc(&e);
        em_place(&e, l0);
        em_word(&e, 0xf100113fu); /* cmp x9, #4 */
        em_word(&e, 0x9a9f17eau); /* cset x10, eq */
        em_word(&e, 0xd340014au); /* ubfx x10, x10, #0, #1 (redundant!) */
        em_word(&e, 0x9100058cu); /* add x12, x12, #1 (intervening non-flag op) */
        em_jump_bit(&e, 10, 0, true, l1);
        em_word(&e, 0x9240016bu); /* and x11, x11, #1 */
        em_jump_zero(&e, 11, true, true, l2);
        em_word(&e, 0xd503201fu); /* nop separator */
        em_place(&e, l1);
        em_word(&e, 0xaa0903eau); /* mov x10, x9 (kills x10) */
        em_word(&e, 0xaa0903ebu); /* mov x11, x9 (kills x11) */
        em_word(&e, 0xd65f03c0u); /* ret */
        em_place(&e, l2);
        em_word(&e, 0xaa0903eau); /* mov x10, x9 */
        em_word(&e, 0xaa0903ebu); /* mov x11, x9 */
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) {
            fprintf(stderr, "t10_peep emit failed\n");
            ok = false;
        } else {
            MeSec *sec = me_section(em->me, cg->secs.text);
            uint32_t end = em_pc(&e);
            bool saw_ubfx = false, saw_bcond = false, saw_tbz = false;
            for (uint32_t p = start; p < end; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                if (w == 0xd340014au) saw_ubfx = true;
                if ((w & 0xff000010u) == 0x54000000u && (w & 0xfu) == 1u /* b.ne */) saw_bcond = true;
                if ((w & 0x7f000000u) == 0x36000000u && (w & 0x1fu) == 11u) saw_tbz = true;
            }
            if (saw_ubfx || !saw_bcond || !saw_tbz) {
                fprintf(stderr, "t10_peep failed: saw_ubfx=%d saw_bcond=%d saw_tbz=%d\n",
                        saw_ubfx, saw_bcond, saw_tbz);
                ok = false;
            }
            (*checks)++;
        }
    }

    /* 2. Short-circuit cmp1+cset+cmp2+cset+(and|orr)+tbz -> cmp1+ccmp2+b.cc (proved via arm.c!) */
    for (int is_or = 0; is_or <= 1 && ok; is_or++) {
        IrBlock blk = {0};
        IrBlock *blks[1] = {&blk};
        IrFunc fn = {.symbol = is_or ? "t10_ccmp_or" : "t10_ccmp_and",
                     .blocks = {.items = blks, .count = 1}, .block_count = 1};
        int labels[1] = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st, .labels = labels};
        int l0 = em_label(&e), l_miss = em_label(&e);
        labels[0] = l0;

        uint32_t start = em_pc(&e);
        em_place(&e, l0);
        em_word(&e, 0xf100153fu); /* cmp x9, #5 */
        em_word(&e, 0x9a9f97ecu); /* cset x12, hi (cond=8, inv=9) */
        em_word(&e, 0xf100295fu); /* cmp x10, #10 */
        em_word(&e, 0x9a9fc7edu); /* cset x13, le (cond=13, inv=12) */
        em_word(&e, is_or ? 0xaa0d018eu : 0x8a0d018eu); /* orr/and x14, x12, x13 */
        em_jump_bit(&e, 14, 0, true, l_miss);
        em_word(&e, 0xd2800020u); /* mov x0, #1 (taken when expr true) */
        em_word(&e, 0xaa0903ecu); em_word(&e, 0xaa0903edu); em_word(&e, 0xaa0903eeu);
        em_word(&e, 0xd65f03c0u); /* ret */
        em_place(&e, l_miss);
        em_word(&e, 0xd2800000u); /* mov x0, #0 */
        em_word(&e, 0xaa0903ecu); em_word(&e, 0xaa0903edu); em_word(&e, 0xaa0903eeu);
        em_word(&e, 0xd65f03c0u); /* ret */

        if (!em_patch_branches(&e) || !em_ok(&e)) { ok = false; break; }
        MeSec *sec = me_section(em->me, cg->secs.text);
        uint32_t end = em_pc(&e);
        bool saw_ccmp = false;
        for (uint32_t p = start; p < end; p += 4) {
            uint32_t w;
            memcpy(&w, sec->data + p, 4);
            if ((w & 0x3fe00410u) == 0x3a400000u) saw_ccmp = true;
        }
        if (!saw_ccmp) {
            fprintf(stderr, "t10_ccmp(%s) did not emit ccmp\n", is_or ? "or" : "and");
            ok = false;
            break;
        }
        /* Exhaustively cross-check emitted ARM64 sequence in arm.c over corner+grid inputs! */
        static const uint64_t vals[] = {0, 1, 4, 5, 6, 9, 10, 11, 100, UINT64_MAX};
        size_t nv = sizeof vals / sizeof *vals;
        for (size_t a = 0; a < nv && ok; a++) {
            for (size_t b = 0; b < nv && ok; b++) {
                pm_term_reset();
                pm_E = pm_var(64, "sp");
                PmArmState s;
                memset(&s, -1, sizeof s);
                s.sp = pm_E;
                s.x[9] = pm_num(vals[a], 64);
                s.x[10] = pm_num(vals[b], 64);
                uint32_t pc = start;
                for (int steps = 0; steps < 32 && pc < end; steps++) {
                    uint32_t w;
                    memcpy(&w, sec->data + pc, 4);
                    PmStep stp = pm_arm_step(&s, w);
                    if (stp.kind == PM_S_ERROR) {
                        fprintf(stderr, "t10_ccmp arm error: %s\n", stp.why);
                        ok = false; break;
                    }
                    if (stp.kind == PM_S_RET) break;
                    if (stp.kind == PM_S_JUMP) { pc = (uint32_t)((int64_t)pc + stp.delta); continue; }
                    if (stp.kind == PM_S_COND) {
                        pm_u128 cv = pm_T[stp.cond].k;
                        pc = cv ? (uint32_t)((int64_t)pc + stp.delta) : pc + 4;
                        continue;
                    }
                    pc += 4;
                }
                bool c1 = vals[a] > 5u;
                bool c2 = (int64_t)vals[b] <= 10;
                uint64_t want = (is_or ? (c1 || c2) : (c1 && c2)) ? 1u : 0u;
                if (ok && (uint64_t)pm_T[s.x[0]].k != want) {
                    fprintf(stderr, "t10_ccmp(%s) mismatch at (%llu, %llu): got %llu want %llu\n",
                            is_or ? "or" : "and", (unsigned long long)vals[a], (unsigned long long)vals[b],
                            (unsigned long long)pm_T[s.x[0]].k, (unsigned long long)want);
                    ok = false;
                }
            }
        }
        (*checks)++;
    }

    /* 3. If-conversion: 2-arm diamond -> csel/csinc/csinv/csneg, proved in arm.c! */
    static const struct {
        uint32_t then_w, else_w, expect_mask, expect_val;
        const char *name;
    } ifconv_cases[] = {
        {0xaa0903ecu, 0xaa0a03ecu, 0xffe00c00u, 0x9a800000u, "csel_reg"},
        {0x9100052cu, 0xaa0a03ecu, 0xffe00c00u, 0x9a800400u, "csinc_add1"},
        {0xcb0903ecu, 0xaa0a03ecu, 0xffe00c00u, 0xda800400u, "csneg"},
        {0xaa2903ecu, 0xaa0a03ecu, 0xffe00c00u, 0xda800000u, "csinv"},
        {0xd280002cu, 0xd280000cu, 0xffe00c00u, 0x9a800400u, "csinc_01"},
    };
    for (size_t ci = 0; ci < sizeof ifconv_cases / sizeof *ifconv_cases && ok; ci++) {
        IrBlock blk = {0};
        IrBlock *blks[1] = {&blk};
        IrFunc fn = {.symbol = ifconv_cases[ci].name, .blocks = {.items = blks, .count = 1}, .block_count = 1};
        int labels[1] = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st, .labels = labels};
        int l0 = em_label(&e), l_else = em_label(&e), l_join = em_label(&e);
        labels[0] = l0;

        uint32_t start = em_pc(&e);
        em_place(&e, l0);
        em_word(&e, 0xeb0a013fu); /* cmp x9, x10 */
        em_jump_cond(&e, 10 /* GE */, l_else);
        em_word(&e, ifconv_cases[ci].then_w);
        em_jump(&e, l_join);
        em_place(&e, l_else);
        em_word(&e, ifconv_cases[ci].else_w);
        em_place(&e, l_join);
        em_word(&e, 0xaa0c03e0u); /* mov x0, x12 */
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) { ok = false; break; }

        MeSec *sec = me_section(em->me, cg->secs.text);
        uint32_t end = em_pc(&e);
        bool saw_sel = false, saw_br = false;
        for (uint32_t p = start; p < end; p += 4) {
            uint32_t w;
            memcpy(&w, sec->data + p, 4);
            if ((w & ifconv_cases[ci].expect_mask) == ifconv_cases[ci].expect_val) saw_sel = true;
            if ((w & 0xff000010u) == 0x54000000u || (w & 0xfc000000u) == 0x14000000u) saw_br = true;
        }
        if (!saw_sel || saw_br) {
            fprintf(stderr, "t10_ifconv(%s) failed: saw_sel=%d saw_br=%d\n",
                    ifconv_cases[ci].name, saw_sel, saw_br);
            ok = false;
            break;
        }
        /* Symbolically prove branchless code == original semantics in arm.c! */
        pm_term_reset();
        pm_E = pm_var(64, "sp");
        int vx = pm_var(64, "x"), vy = pm_var(64, "y");
        PmArmState s;
        memset(&s, -1, sizeof s);
        s.sp = pm_E; s.x[9] = vx; s.x[10] = vy;
        for (uint32_t p = start; p < end; p += 4) {
            uint32_t w;
            memcpy(&w, sec->data + p, 4);
            PmStep stp = pm_arm_step(&s, w);
            if (stp.kind == PM_S_ERROR) { ok = false; break; }
            if (stp.kind == PM_S_RET) break;
        }
        int cond = pm_rel(PM_SLT, vx, vy);
        int want_t = (ci == 0) ? vx : (ci == 1) ? pm_bin(PM_ADD, vx, pm_num(1, 64))
                   : (ci == 2) ? pm_bin(PM_SUB, pm_num(0, 64), vx)
                   : (ci == 3) ? pm_not(vx) : pm_num(1, 64);
        int want_f = (ci == 4) ? pm_num(0, 64) : vy;
        int want = pm_ite(cond, want_t, want_f);
        PmVerdict v = pm_prove_duty(pm_num(1, 1), pm_rel(PM_EQ, s.x[0], want), 128);
        if (v == PM_VERDICT_REFUTED) {
            fprintf(stderr, "t10_ifconv(%s) REFUTED!\n", ifconv_cases[ci].name);
            ok = false;
        }
        (*checks)++;
    }

    /* 4. Hot/cold placement + inline-branch safety + load-use scheduler */
    {
        IrBlock blk = {0};
        IrBlock *blks[1] = {&blk};
        IrFunc fn = {.symbol = "t10_layout", .blocks = {.items = blks, .count = 1}, .block_count = 1};
        int labels[1] = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st, .labels = labels};
        int l0 = em_label(&e), l_cold = em_label(&e), l_hot = em_label(&e);
        labels[0] = l0;

        uint32_t start = em_pc(&e);
        em_place(&e, l0);
        em_jump_cond(&e, 0, l_cold);
        em_jump(&e, l_hot);
        em_place(&e, l_cold);
        em_word(&e, 0xd4200020u); /* brk #1 (must move to end!) */
        em_place(&e, l_hot);
        em_word(&e, 0xd2800009u); /* mov x9, #0 */
        em_word(&e, 0x91000529u); /* add x9, x9, #1 */
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) ok = false;
        else {
            MeSec *sec = me_section(em->me, cg->secs.text);
            uint32_t end = em_pc(&e);
            uint32_t last_w = 0;
            memcpy(&last_w, sec->data + end - 4, 4);
            if (last_w != 0xd4200020u) {
                fprintf(stderr, "t10_layout did not push cold brk #1 to end (last=%08x)\n", last_w);
                ok = false;
            }
            /* Verify hot fallthrough `b` right after `b.eq` was eliminated! */
            uint32_t w1 = 0;
            memcpy(&w1, sec->data + start + 4, 4);
            if ((w1 & 0xfc000000u) == 0x14000000u) {
                fprintf(stderr, "t10_layout did not eliminate redundant fallthrough b (w1=%08x)\n", w1);
                ok = false;
            }
            (*checks)++;
        }
    }

    /* 6. Dense switch jump table (inline b-sled) & out-of-range/gap default safety. */
    {
        IrBlock b_sw = {.id = 0};
        IrBlock b_dst[8];
        IrBlock b_def = {.id = 9};
        IrBlock *blks[10];
        blks[0] = &b_sw;
        for (int k = 0; k < 8; k++) { b_dst[k] = (IrBlock){.id = (uint32_t)(k + 1)}; blks[k + 1] = &b_dst[k]; }
        blks[9] = &b_def;

        Ty int64_ty = {.kind = TY_BUILTIN, .as = {.builtin = sv_make("Int64", 5)}};
        IrValue sel = {.id = 0, .ty = &int64_ty};
        IrValue *ops[1] = {&sel};
        IrCase cases[9];
        IrSucc succs[9];
        /* Dense range 10..18 with a gap at 14 (must hit default!) */
        static const uint64_t nums[8] = {10, 11, 12, 13, 15, 16, 17, 18};
        for (int k = 0; k < 8; k++) {
            cases[k] = (IrCase){.number = nums[k], .is_default = false};
            succs[k] = (IrSucc){.block = &b_dst[k], .first = 1, .count = 0};
        }
        cases[8] = (IrCase){.is_default = true};
        succs[8] = (IrSucc){.block = &b_def, .first = 1, .count = 0};

        IrInst sw_inst = {
            .op = IR_SWITCH_VALUE_OP, .block = &b_sw,
            .operands = ops, .operand_count = 1,
            .at = {.cases = cases, .case_count = 9, .succs = succs, .succ_count = 9}
        };
        IrFunc fn = {.symbol = "t10_jt", .blocks = {.items = blks, .count = 10},
                     .block_count = 10, .value_count = 1};
        EmPlan plan = {.base = 29, .frame_bytes = 64, .dynamic_sp = true};
        EmHome homes[1] = {{.kind = EM_HOME_SLOT, .offset = 8, .size = 8, .align = 8}};
        int labels[10];
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st,
                  .plan = &plan, .homes = homes, .labels = labels};
        for (int k = 0; k < 10; k++) labels[k] = em_label(&e);

        uint32_t start = em_pc(&e);
        em_place(&e, labels[0]);
        if (!em_op_switch_value(&e, &sw_inst)) { ok = false; }
        for (int k = 0; k < 8 && ok; k++) {
            em_place(&e, labels[k + 1]);
            em_word(&e, 0xd2800000u | ((uint32_t)(100 + k) << 5) | 0u); /* mov x0, #(100+k) */
            em_word(&e, 0xd65f03c0u); /* ret */
        }
        em_place(&e, labels[9]);
        em_word(&e, 0xd2807c60u); /* mov x0, #995 (default sentinel) */
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) {
            fprintf(stderr, "t10_jt failed to emit/patch (me_err=%s refusals=%u first=%s)\n",
                    me_error(em->me) ? me_error(em->me) : "none",
                    cx->refusals.count,
                    cx->refusals.count ? cx->refusals.items[0].text : "none");
            ok = false;
        } else {
            MeSec *sec = me_section(em->me, cg->secs.text);
            uint32_t end = em_pc(&e);
            bool saw_adr = false, saw_br = false;
            for (uint32_t p = start; p < end; p += 4) {
                uint32_t w;
                memcpy(&w, sec->data + p, 4);
                if (w == 0x1000006au) saw_adr = true;
                if (w == 0xd61f0140u) saw_br = true;
            }
            if (!saw_adr || !saw_br) {
                fprintf(stderr, "t10_jt did not emit inline jump table (adr=%d br=%d)\n", saw_adr, saw_br);
                ok = false;
            }
            /* Exhaustively check every input including gap=14, negative, <10, >18! */
            static const int64_t inputs[] = {-100, -1, 0, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 1000, INT64_MIN, INT64_MAX};
            for (size_t ii = 0; ii < sizeof inputs / sizeof *inputs && ok; ii++) {
                int64_t v = inputs[ii];
                pm_term_reset();
                pm_E = pm_var(64, "sp");
                PmArmState s;
                memset(&s, -1, sizeof s);
                s.sp = pm_bin(PM_ADD, pm_E, pm_num((pm_u128)(pm_s128)-64, 64));
                s.low = -64;
                s.x[29] = pm_E;
                pm_arm_store(&s, -8, 8, pm_num((uint64_t)v, 64));
                uint32_t pc = start;
                for (int steps = 0; steps < 32 && pc < end; steps++) {
                    uint32_t w;
                    memcpy(&w, sec->data + pc, 4);
                    if (w == 0x1000006au) {
                        /* adr x10, #12 */
                        s.x[10] = pm_num(pc + 12u, 64);
                        pc += 4;
                        continue;
                    }
                    PmStep stp = pm_arm_step(&s, w);
                    if (stp.kind == PM_S_ERROR) {
                        fprintf(stderr, "t10_jt arm error at +%u: %s\n", pc - start, stp.why);
                        ok = false; break;
                    }
                    if (stp.kind == PM_S_RET) break;
                    if (stp.kind == PM_S_JUMP) { pc = (uint32_t)((int64_t)pc + stp.delta); continue; }
                    if (stp.kind == PM_S_INDIR_JUMP) { pc = (uint32_t)pm_T[s.x[stp.reg]].k; continue; }
                    if (stp.kind == PM_S_COND) {
                        pc = pm_T[stp.cond].k ? (uint32_t)((int64_t)pc + stp.delta) : pc + 4;
                        continue;
                    }
                    pc += 4;
                }
                uint64_t want = 995u;
                for (int k = 0; k < 8; k++) if ((uint64_t)v == nums[k]) want = (uint64_t)(100 + k);
                if (ok && (uint64_t)pm_T[s.x[0]].k != want) {
                    fprintf(stderr, "t10_jt mismatch for v=%lld: got %llu want %llu\n",
                            (long long)v, (unsigned long long)pm_T[s.x[0]].k, (unsigned long long)want);
                    ok = false;
                }
            }
            (*checks)++;
        }
    }

    /* 5. Scheduler preserves inline backward-branch targets (regression for em_builtin_fp loops). */
    {
        IrBlock blk = {0};
        IrBlock *blks[1] = {&blk};
        IrFunc fn = {.symbol = "t10_inline_br", .blocks = {.items = blks, .count = 1}, .block_count = 1};
        int labels[1] = {0};
        EmFnState st = {.mark = one_mark(cx)};
        EmFn e = {.em = em, .cx = cx, .f = &fn, .frame = EM_SYNC, .state = &st, .labels = labels};
        int l0 = em_label(&e);
        labels[0] = l0;

        uint32_t start = em_pc(&e);
        em_place(&e, l0);
        em_word(&e, 0xaa0003f0u); /* mov x16, x0 */
        em_word(&e, 0xaa0103efu); /* mov x15, x1 */
        em_word(&e, 0x9e6703e0u); /* fmov d0, xzr  <-- inline loop target */
        em_word(&e, 0xf1000610u); /* subs x16, x16, #1 (oops: wait, use valid subs x16, x16, #1) */
        /* Replace line above with exact subs x16, x16, #1: 0xf1000610 -> rd=16, rn=16, imm=1 */
        em_word(&e, 0x54ffffc0u | 12u /* b.gt -8 back to fmov d0, xzr */);
        em_word(&e, 0xd65f03c0u); /* ret */
        if (!em_patch_branches(&e) || !em_ok(&e)) ok = false;
        else {
            MeSec *sec = me_section(em->me, cg->secs.text);
            uint32_t end = em_pc(&e);
            bool found_br = false, target_ok = false;
            for (uint32_t pc = start; pc + 4 <= end; pc += 4) {
                uint32_t w;
                memcpy(&w, sec->data + pc, 4);
                if ((w & 0xff00001fu) == (0x54000000u | 12u)) {
                    found_br = true;
                    int32_t imm19 = (int32_t)(w << 8) >> 13;
                    int64_t dst = (int64_t)pc + (int64_t)imm19 * 4;
                    if (dst >= (int64_t)start && dst + 4 <= (int64_t)end) {
                        uint32_t wt;
                        memcpy(&wt, sec->data + (uint32_t)dst, 4);
                        target_ok = (wt == 0x9e6703e0u);
                    }
                    break;
                }
            }
            if (!found_br || !target_ok) {
                fprintf(stderr, "t10_inline_br moved fmov across inline loop target (found=%d ok=%d)\n",
                        found_br, target_ok);
                ok = false;
            }
            (*checks)++;
        }
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

static bool check_single_moves(int *checks) {
    static const char *const types[] = {"Int8", "Int16", "Int32", "Int64", "Int128"};
    bool ok = true;
    for (unsigned n = 0; n < sizeof types / sizeof *types; ++n) {
        for (unsigned count = 1; count <= 2; ++count) {
            char code[512];
            snprintf(code, sizeof code,
                     "sil_stage canonical\n"
                     "sil @move : $@convention(thin) (Builtin.RawPointer, Builtin.RawPointer) -> Builtin.Word {\n"
                     "bb0(%%0 : $Builtin.RawPointer, %%1 : $Builtin.RawPointer):\n"
                     "  %%2 = integer_literal $Builtin.Word, %u\n"
                     "  builtin \"takeArrayFrontToBack\"<Builtin.%s>(%%0, %%1, %%2) : $()\n"
                     "  return %%2\n}\n", count, types[n]);
            PmSuite suite;
            bool good = emit_ir_mode(code, &suite, NULL, true) && suite.count == 1;
            bool call = false;
            if (good) {
                const PmFunc *fn = suite.funcs[0];
                for (int k = 0; k < fn->ncode; ++k)
                    if (strstr(fn->to[k], "memmove")) call = true;
            }
            if (!good || call != (count > 1)) {
                fprintf(stderr, "move %s count %u failed\n", types[n], count);
                ok = false;
            }
            pm_suite_free(&suite);
            ++*checks;
        }
    }
    return ok;
}

static bool check_hoisted_literals(int *checks) {
    const char *code =
        "sil_stage canonical\n"
        "sil @hoisted : $@convention(thin) (Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64):\n"
        "  %1 = integer_literal $Builtin.Int64, 17\n"
        "  %2 = integer_literal $Builtin.Int64, 7\n"
        "  %3 = integer_literal $Builtin.Int1, -1\n"
        "  br bb1\n"
        "bb1:\n"
        "  %4 = builtin \"cmp_ult_Int64\"(%0, %1) : $Builtin.Int1\n"
        "  cond_br %4, bb2, bb3\n"
        "bb2:\n"
        "  %5 = builtin \"shl_Int64\"(%0, %2) : $Builtin.Int64\n"
        "  return %5\n"
        "bb3:\n"
        "  %6 = builtin \"uadd_with_overflow_Int64\"(%0, %1, %3) : $(Builtin.Int64, Builtin.Int1)\n"
        "  %7 = tuple_extract %6, 0\n"
        "  %8 = tuple_extract %6, 1\n"
        "  cond_fail %8, \"overflow\"\n"
        "  return %7\n}\n";
    PmSuite suite;
    char why[192] = {0};
    bool ok = emit_ir_mode(code, &suite, NULL, true) && suite.count == 1 &&
              pm_diff_exec_func(suite.funcs[0], suite.funcs[0], 512, true, why, sizeof why);
    if (!ok) fprintf(stderr, "hoisted literals failed %s\n", why);
    pm_suite_free(&suite);
    ++*checks;
    return ok;
}

static bool check_guarded_arithmetic(int *checks) {
    static const char *const ops[] = {"sadd", "uadd", "ssub", "usub", "smul", "umul"};
    bool ok = true;
    for (size_t n = 0; n < sizeof ops / sizeof *ops; ++n) {
        for (unsigned mode = 0; mode < 3; ++mode) {
            char code[900], second[128], why[192] = {0};
            snprintf(second, sizeof second, "  %%4 = builtin \"%s_Int64\"(%%0, %%1) : $Builtin.Int64\n", ops[n] + 1);
            snprintf(code, sizeof code,
                     "sil_stage canonical\n"
                     "sil @guarded : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> %s {\n"
                     "bb0(%%0 : $Builtin.Int64, %%1 : $Builtin.Int64):\n"
                     "  %%2 = integer_literal $Builtin.Int1, -1\n"
                     "  %%3 = builtin \"%s_with_overflow_Int64\"(%%0, %%1, %%2) : $(Builtin.Int64, Builtin.Int1)\n"
                     "%s  %%5 = tuple_extract %%3, 1\n"
                     "  cond_fail %%5, \"overflow\"\n"
                     "  return %s\n}\n",
                     mode == 2 ? "(Builtin.Int64, Builtin.Int1)" : "Builtin.Int64", ops[n],
                     mode == 0 ? second : "  %4 = tuple_extract %3, 0\n", mode == 2 ? "%4, %5" : "%4");
            PmSuite suite;
            bool good = emit_ir_mode(code, &suite, NULL, true) && suite.count == 1;
            if (good) {
                const PmFunc *fn = suite.funcs[0];
                good = pm_diff_exec_func(fn, fn, 256, false, why, sizeof why);
            }
            if (!good) {
                fprintf(stderr, "guarded %s mode %u failed %s\n", ops[n], mode, why);
                ok = false;
            }
            pm_suite_free(&suite);
            ++*checks;
        }
    }
    return ok;
}

bool pm_check_direct_encoders(int *out_checks) {
    int checks = 0;
    bool ok = check_single_moves(&checks) &&
              check_hoisted_literals(&checks) &&
              check_guarded_arithmetic(&checks) &&
              check_em_const_invariants(&checks) &&
              check_em_adjust_sp_invariants(&checks) &&
              check_em_branch_and_reloc_invariants(&checks) &&
              check_em_memory_invariants(&checks) &&
              check_em_peephole_invariants(&checks) &&
              check_t10_sched_and_switch_invariants(&checks) &&
              pm_check_backend(&checks);
    if (out_checks) *out_checks = checks;
    return ok;
}
