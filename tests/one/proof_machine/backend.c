/* Native differential tests for the outlined map leaves and cold call
 * preservation. Each case also checks the nonvolatile register set. */
#include "pm.h"
#include "abi_internal.h"
#include "em_internal.h"
#include "em_regalloc.h"
#include "ir.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef enum MapTest { DOUBLE_SUB, FLOAT_SUB, WORD_MUL, LONG_MUL, DOUBLE_CHOOSE,
                       WORD_MIN, LONG_UMAX, DOUBLE_TIE, DOUBLE_ROOT, FLOAT_IN_PLACE,
                       LONG_STREAMS, DOUBLE_COPY, FLOAT_FILL, LONG_FILL, DOUBLE_AXPY,
                       FLOAT_AXPY, DOUBLE_ADD, MAP_TEST_COUNT } MapTest;

static void scalar_step(MapTest test, uint8_t *dst, const uint8_t *src, uint64_t scale) {
    if (test == DOUBLE_COPY) {
        uint64_t bits;
        memcpy(&bits, src, sizeof bits);
        memcpy(dst, &bits, sizeof bits);
    } else if (test == FLOAT_FILL || test == LONG_FILL) {
        memcpy(dst, &scale, test == LONG_FILL ? 8 : 4);
    } else if (test == FLOAT_IN_PLACE) {
        float a;
        memcpy(&a, dst, 4);
        float r = -sqrtf(fabsf(a));
        memcpy(dst, &r, 4);
    } else if (test == DOUBLE_AXPY || test == DOUBLE_ADD) {
        double a, b, s;
        memcpy(&a, dst, 8); memcpy(&b, src, 8); memcpy(&s, &scale, 8);
        volatile double product = test == DOUBLE_AXPY ? s * b : b;
        double r = a + product;
        memcpy(dst, &r, 8);
    } else if (test == FLOAT_AXPY) {
        float a, b, s;
        memcpy(&a, dst, 4); memcpy(&b, src, 4); memcpy(&s, &scale, 4);
        volatile float product = s * b;
        float r = a + product;
        memcpy(dst, &r, 4);
    } else if (test == FLOAT_SUB) {
        float a, b, s;
        memcpy(&a, dst, 4); memcpy(&b, src, 4); memcpy(&s, &scale, 4);
        volatile float product = b * s;
        float r = a - product;
        memcpy(dst, &r, 4);
    } else if (test == DOUBLE_SUB || test == DOUBLE_CHOOSE || test == DOUBLE_TIE || test == DOUBLE_ROOT) {
        double a, b, s, r;
        memcpy(&a, dst, 8); memcpy(&b, src, 8); memcpy(&s, &scale, 8);
        if (test == DOUBLE_CHOOSE) r = a < b ? a : b;
        else if (test == DOUBLE_TIE) r = a <= b ? b : a;
        else if (test == DOUBLE_ROOT) {
            volatile double quotient = sqrt(fabs(b)) / a;
            r = -quotient;
        } else {
            volatile double product = b * s;
            r = a - product;
        }
        memcpy(dst, &r, 8);
    } else if (test == WORD_MIN) {
        int32_t a, b;
        memcpy(&a, dst, 4); memcpy(&b, src, 4);
        if (b < a) memcpy(dst, &b, 4);
    } else {
        uint64_t a = 0, b = 0;
        size_t size = test == WORD_MUL ? 4 : 8;
        memcpy(&a, dst, size); memcpy(&b, src, size);
        uint64_t r = test == LONG_UMAX ? (a > b ? a : b) : ((a + scale) * b) ^ (a | b);
        memcpy(dst, &r, size);
    }
}

static bool run_map(EmModule *em, MapTest test, int *checks) {
    static const char *const descriptors[] = {
        "d_01xms", "f_01xms", "i_0xa1m01oe", "l_0xa1m01oe", "d_01l", "i_01l", "l_01v",
        "d_01G", "d_1br0dn", "f_0brn", "l_12a3exhym", "d_1", "f_x", "l_x",
        "d_0x1ma", "f_0x1ma", "d_01a"
    };
    const char *desc = descriptors[test];
    const bool wide = desc[0] == 'd' || desc[0] == 'l';
    const char *lane = desc[0] == 'd' ? "FPIEEE64" : desc[0] == 'f' ? "FPIEEE32" :
                       wide ? "Int64" : "Int32";
    const Ty *raw = ty_builtin(em->cx, "RawPointer");
    bool fill = test == FLOAT_FILL || test == LONG_FILL;
    unsigned pointers = test == FLOAT_IN_PLACE || fill ? 1 : test == LONG_STREAMS ? 4 : 2;
    unsigned nparams = 1 + pointers + (strchr(desc, 'x') != NULL) + (strchr(desc, 'y') != NULL);
    IrSlotTy params[7];
    for (unsigned k = 0; k < nparams; ++k) {
        const Ty *ty = k == 1 ? ty_builtin(em->cx, "Int64") : k <= pointers ? raw : ty_builtin(em->cx, lane);
        params[k] = (IrSlotTy){.ty = ty, .conv = IR_IN_TRIVIAL};
    }
    const IrSig *sig = ir_sig(em->cx, &(IrSig){.rep = IR_REP_THIN, .params = params,
                                .param_count = nparams});
    const char *sym = one_printf(em->cx->arena, "___one_map_v1_%s", desc);
    IrFunc *decl = ir_func(em->ir, sym + 1, IR_EXTERNAL, sig, NULL);
    if (!decl) return false;
    decl->is_thunk = true;
    int idx = me_undef(em->me, sym);
    if (idx < 0 || !em_emit_dyn_alloc_helpers(em)) return false;
    int text = em->cg->secs.text;
    MeSec *sec = me_section(em->me, text);
    size_t start = em->me->syms[idx].sec_off;
    uint32_t code[257];
    if (em->me->syms[idx].sec_idx != text || !sec || start >= sec->len ||
        sec->len - start > sizeof code - 4) return false;
    /* Pass the low bits of the fourth argument to the first floating register. */
    code[0] = 0x9e670060u;
    memcpy(code + 1, sec->data + start, sec->len - start);
    size_t words = (sec->len - start) / 4 + 1;
    bool has_pair = false;
    for (size_t k = 1; k < words; ++k)
        if ((code[k] & 0xffff0000u) == 0xac810000u) has_pair = true;
    if (!has_pair) return false;
    static const uint64_t doubles[] = {
        0, UINT64_C(0x8000000000000000), 1, UINT64_C(0x0010000000000000),
        UINT64_C(0x3ff0000000000002), UINT64_C(0x3ff0000000000001),
        UINT64_C(0xc004000000000000), UINT64_C(0x7ff8000000000042),
        UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000)
    };
    static const uint32_t floats[] = {
        0, 0x80000000u, 1, 0x00800000u, 0x3f800002u, 0x3f800001u,
        0xc0200000u, 0x7fc00042u, 0x7f800000u, 0xff800000u
    };
    uint64_t scale = desc[0] == 'f' ? 0x3f800001u : desc[0] == 'd' ?
                     UINT64_C(0x3ff0000000000001) : UINT64_C(0x7edcba987654321f);
    size_t width = wide ? 8 : 4;
    for (unsigned n = 0; n <= 35; ++n) {
        if (test == FLOAT_FILL) scale = n & 1 ? 0x80000000u : 0xffc01234u;
        const int offsets[] = {0, 1, -1, 3, -5, (int)n, 40};
        for (unsigned k = 0; k < sizeof offsets / sizeof *offsets; ++k) {
            uint64_t actual[96], expected[96];
            uint8_t *bytes = (uint8_t *)actual;
            uint64_t state = 1;
            for (unsigned j = 0; j < sizeof actual / width; ++j) {
                state = state * UINT64_C(6364136223846793005) + 1;
                uint64_t bits = desc[0] == 'd' ? doubles[j % 10] :
                                desc[0] == 'f' ? floats[j % 10] : state;
                memcpy(bytes + j * width, &bits, width);
            }
            memcpy(expected, actual, sizeof actual);
            size_t out = 9 * width, in = (size_t)(9 + offsets[k]) * width;
            uint64_t args[8] = {(uintptr_t)(bytes + out), n, (uintptr_t)(bytes + in), scale};
            if (fill) args[2] = scale;
            if (test == LONG_STREAMS) {
                /* Only the last input may alias the destination. */
                args[4] = args[2];
                args[2] = (uintptr_t)(actual + 50);
                args[3] = (uintptr_t)(actual + 53);
                args[5] = scale;
                args[6] = UINT64_C(0x14572a3bc6de189f);
                for (unsigned j = 0; j < n; ++j) {
                    uint64_t sum = expected[50 + j] + expected[53 + j];
                    expected[9 + j] = ((sum ^ expected[in / width + j]) & scale) * args[6];
                }
            } else {
                for (unsigned j = 0; j < n; ++j)
                    scalar_step(test, (uint8_t *)expected + out + j * width,
                                (uint8_t *)expected + in + j * width, scale);
            }
            int ran = pm_cpu_call(code, words, args);
            if (ran < 0) return true;
            if (!ran || memcmp(actual, expected, sizeof actual)) {
                fprintf(stderr, "FAIL map %s, count %u, separation %d\n", desc, n, offsets[k]);
                return false;
            }
            ++*checks;
        }
    }
    return true;
}

static IrValue *binary(IrB *b, const char *name, const Ty *ty, IrValue *x, IrValue *y) {
    return irb_builtin(b, name, NULL, ty, (IrValue *[]){x, y}, 2);
}

/* More live scalars than preserved registers and a two-call fallback.
 * The fallback either rejoins the latch or exits after consuming the
 * last copies of its arguments. */
static bool run_pressure(EmModule *em, bool fp, bool slots, bool exits, int *checks) {
    OneCx *cx = em->cx;
    const Ty *raw = ty_builtin(cx, "RawPointer"), *word = ty_builtin(cx, "Int64");
    const Ty *bit = ty_builtin(cx, "Int1"), *lane = fp ? ty_builtin(cx, "FPIEEE64") : word;
    IrSlotTy params[] = {{.ty = raw, .conv = IR_IN_TRIVIAL}, {.ty = word, .conv = IR_IN_TRIVIAL},
                         {.ty = word, .conv = IR_IN_TRIVIAL}};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = params, .param_count = 3});
    unsigned argc = slots ? 1 : 8;
    IrSlotTy call_params[8];
    for (unsigned k = 0; k < argc; ++k)
        call_params[k] = (IrSlotTy){.ty = slots ? word : lane, .conv = IR_IN_TRIVIAL};
    if (argc == 8) call_params[0] = params[0];
    const IrSig *external = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = call_params,
                                                .param_count = argc});
    const char *callee = slots ? "fallback" : fp ? "fallback_floats" : "fallback_args";
    IrFunc *call = ir_func(em->ir, callee, IR_EXTERNAL, external, NULL);
    const char *name = one_printf(cx->arena, "sum_%u_%u_%u", (unsigned)fp, (unsigned)slots, (unsigned)exits);
    IrFunc *f = ir_func(em->ir, name, IR_PRIVATE, sig, NULL);
    IrB b = ir_builder(f);
    IrValue **args = b.block->params.items;
    IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], lane);
    IrValue *values[13];
    unsigned count = fp ? 11 : 13;
    for (unsigned k = 0; k < count; ++k) {
        IrValue *addr = irb_index_addr(&b, base, irb_int(&b, word, k));
        IrValue *v = irb_load(&b, addr, IR_F_TRIVIAL);
        if (slots) {
            values[k] = irb_alloc_stack(&b, lane, NULL);
            irb_store(&b, v, values[k], IR_F_TRIVIAL);
        } else values[k] = v;
    }
    IrBlock *head = irb_block(&b), *test = irb_block(&b), *setup = irb_block(&b);
    IrBlock *slow = irb_block(&b), *hot = irb_block(&b), *done = irb_block(&b);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    IrValue *acc = irb_param(&b, head, lane, false, IR_NONE);
    IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
    IrValue *initial = fp ? irb_float(&b, lane, 0) : zero;
    IrValue *out = slots
        ? irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){args[0], irb_int(&b, word, 8)},
                   2, NULL, NULL, 0)->results[0]
        : irb_index_addr(&b, base, one);
    irb_br(&b, head, (IrValue *[]){zero, initial}, 2);
    irb_at(&b, head);
    irb_cond_br(&b, binary(&b, "cmp_slt_Int64", bit, iv, args[1]), test, done);
    irb_at(&b, test);
    irb_cond_br(&b, binary(&b, "cmp_eq_Int64", bit, iv, args[2]), setup, hot);
    irb_at(&b, setup);
    IrValue *ref = irb_func_ref(&b, call);
    irb_br(&b, slow, NULL, 0);
    irb_at(&b, slow);
    IrValue *call_args[8] = {argc == 8 ? args[0] : iv};
    for (unsigned j = 0; j < 2; ++j) {
        for (unsigned k = 1; k < argc; ++k)
            call_args[k] = values[fp ? k + 3 : exits && !j && k <= 6 ? k - 1 : k + 5];
        irb_apply(&b, ref, NULL, call_args, argc, 0);
    }
    irb_br(&b, exits ? done : hot, NULL, 0);
    irb_at(&b, hot);
    IrValue *sum = acc;
    for (unsigned k = 0; k < count; ++k) {
        IrValue *v = slots ? irb_load(&b, values[k], IR_F_TRIVIAL) : values[k];
        sum = binary(&b, fp ? "fadd_FPIEEE64" : "add_Int64", lane, sum, v);
    }
    if (!fp && argc == 8)
        for (unsigned k = 0; k < 6; ++k)
            sum = binary(&b, "add_Int64", word, sum, values[k]);
    sum = binary(&b, fp ? "fadd_FPIEEE64" : "add_Int64", lane, sum, initial);
    IrValue *next = binary(&b, "add_Int64", word, iv, one);
    irb_br(&b, head, (IrValue *[]){next, sum}, 2);
    irb_at(&b, done);
    if (slots) out = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, out, lane);
    irb_store(&b, acc, out, IR_F_TRIVIAL);
    if (slots) for (unsigned k = count; k; --k) irb_dealloc_stack(&b, values[k - 1]);
    irb_return(&b, NULL);
    f->stage = IR_CANONICAL;
    ir_preds(f);
    if (!ir_verify_func(em->ir, f)) return false;

    uint32_t original = f->value_count;
    const char *why = NULL;
    EmFnState state = {.mark = one_mark(cx)};
    EmPlan plan = {0};
    EmFn e = {.em = em, .cx = cx, .f = f, .frame = EM_SYNC, .state = &state,
              .plan = &plan, .abi = abi_entry_checked(cx, f, &why)};
    if (!e.abi || !em_plan(&e, &plan) || !em_ok(&e)) return false;
    if (f->value_count != original || slow->first->op != IR_APPLY_OP ||
        e.f == f || !ir_verify_func(em->ir, f)) return false;
    unsigned spills = 0, reloads = 0, staged = 0, remat = 0;
    for (uint32_t j = 0; j < e.f->blocks.count; ++j) {
        const IrBlock *bb = e.f->blocks.items[j];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (bb->id == hot->id && i->op == IR_BUILTIN_OP &&
                (i->results[0]->id == next->id || i->results[0]->id == sum->id)) {
                IrValue *imm = i->operands[1];
                if (!imm->def || imm->block != bb || imm->id < original) return false;
                if (imm->def->op == IR_INTEGER_LITERAL_OP &&
                    (em_reg_of(&e, imm) || e.homes[imm->id].offset)) return false;
                if (imm->def->op == IR_FLOAT_LITERAL_OP &&
                    (!em_fp_reg_of(&e, imm) || e.homes[imm->id].offset)) return false;
                ++remat;
            }
            if (bb->id == done->id && i->op == IR_STORE_OP) {
                IrValue *addr = i->operands[1];
                if (slots) {
                    if (!addr->def || addr->def->op != IR_POINTER_TO_ADDRESS_OP ||
                        e.homes[addr->id].offset) return false;
                    addr = addr->def->operands[0];
                }
                if (!addr->def || addr->def->op != (slots ? IR_INDEX_RAW_POINTER_OP : IR_INDEX_ADDR_OP) ||
                    addr->block != bb ||
                    addr->id < original || e.homes[addr->id].offset) return false;
                ++remat;
            }
            if (i->op == IR_MOVE_VALUE_OP) {
                if (bb->id != slow->id) return false;
                if (em_reg_of(&e, i->results[0]) || em_fp_reg_of(&e, i->results[0])) ++reloads;
                else ++spills;
            }
            if (bb->id == slow->id && i->op == IR_LOAD_OP) ++spills;
            if (bb->id == slow->id && i->op == IR_STORE_OP) ++reloads;
            if (i->op == IR_APPLY_OP) {
                for (unsigned k = 1; k < i->operand_count; ++k) {
                    IrValue *v = i->operands[k];
                    int r = em_reg_of(&e, v);
                    if ((r && r < 19) || em_fp_reg_of(&e, v)) return false;
                    if (v->def && v->def->op == IR_MOVE_VALUE_OP) ++staged;
                }
            }
        }
    }
    if (remat != 3 || !spills || (exits ? spills <= reloads : spills != reloads) ||
        (argc == 8 && !staged)) {
        fprintf(stderr, "FAIL %s, %u saves, %u reloads\n", name, spills, reloads);
        return false;
    }
    ++*checks;
    MeSec *sec = me_section(em->me, em->cg->secs.text);
    size_t first = sec->nrels;
    if (!em_function(em, f)) return false;
    int idx = me_find_sym(em->me, one_printf(cx->scratch, "_%s", name));
    if (idx < 0 || sec->nrels != first + 2) return false;
    size_t start = em->me->syms[idx].sec_off, words = (sec->len - start) / 4;
    uint32_t code[2048];
    if (words > 1984) return false;
    memcpy(code, sec->data + start, words * 4);
    /* Link both calls to a stub that overwrites every volatile home. */
    for (size_t k = first; k < sec->nrels; ++k) {
        size_t at = ((size_t)sec->rels[k].r_address - start) / 4;
        if (at >= words || (code[at] >> 26) != 0x25) return false;
        code[at] = 0x94000000u | (uint32_t)(words - at);
    }
    for (unsigned r = 1; r < argc; ++r) {
        if (fp) code[words++] = 0x9e780009u | ((r - 1) << 5); /* fcvtzs x9, arg */
        code[words++] = 0xf100001fu | ((r + (fp ? 4 : 6)) << 10) | ((fp ? 9 : r) << 5);
        code[words++] = 0x54000040u; /* b.eq +8 */
        code[words++] = 0xf900341fu; /* clear data[13] on argument mismatch */
    }
    for (unsigned r = 0; r <= 8; ++r) code[words++] = 0xaa1f03e0u | r;
    for (unsigned r = 0; r < 32; ++r)
        if (r < 8 || r > 15) code[words++] = 0x4f00e400u | r;
    code[words++] = 0xd65f03c0u;
    for (unsigned hit = 0; hit <= 9; ++hit) {
        uint64_t data[14] = {[13] = 1};
        uint64_t per_trip = 0;
        for (unsigned k = 0; k < count; ++k) {
            data[k] = exits && !fp && k < 6 ? k + 7 : k + 1;
            per_trip += data[k] * (!fp && argc == 8 && k < 6 ? 2 : 1);
            double val = (double)data[k];
            if (fp) memcpy(data + k, &val, sizeof val);
        }
        uint64_t input[] = {(uintptr_t)data, 9, hit, 0, 0, 0, 0, 0};
        int ran = pm_cpu_call(code, words, input);
        if (ran < 0) return true;
        uint64_t expected = (exits ? hit : 9) * per_trip;
        double number = (double)expected;
        if (fp) memcpy(&expected, &number, sizeof expected);
        if (!ran || !data[13] || data[1] != expected) {
            fprintf(stderr, "FAIL %s, call at iteration %u\n", name, hit);
            return false;
        }
        ++*checks;
    }
    return true;
}

bool pm_check_backend(int *checks) {
    OneCx *cx = one_test_cx("M");
    OneOptions options = *cx->options;
    options.optimize = ONE_LEVEL_SPEED;
    cx->options = &options;
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "M");
    EmModule *em = em_module_new(cx, ir_module_new(cx), cg);
    bool ok = em != NULL;
    if (ok) ok = pm_check_vectors(em, checks);
    for (int k = DOUBLE_SUB; ok && k < MAP_TEST_COUNT; ++k)
        ok = run_map(em, (MapTest)k, checks);
    for (unsigned k = 0; ok && k < 4; ++k)
        ok = run_pressure(em, k & 1, k & 2, false, checks);
    if (ok) ok = run_pressure(em, false, false, true, checks);
    if (ok) ok = run_pressure(em, true, false, true, checks);
    if (!ok) fprintf(stderr, "FAIL backend checks (%s)\n",
                     cx->refusals.count ? cx->refusals.items[0].text : "unexpected code");
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}
