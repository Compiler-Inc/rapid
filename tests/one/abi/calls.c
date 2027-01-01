/* Random C functions, called through AbiCall records.
 *   calls gen SEED COUNT > cases.c     functions, compiled by the stock C compiler, and their descriptions
 *   calls                              linked with cases.o: calls each one with registers and stack filled from
 *                                      the record, everything that the record does not promise being noise */
#include "calls.h"
#include "fixture.h"

/* ---- Generator ---- */

static uint64_t state;
static uint32_t rnd(uint32_t n) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)((state >> 20) % n);
}

typedef struct { const char *c, *builtin; char sign, lane; } Scalar;
static const Scalar scalars[] = {
    {"int8_t", "Int8", 's', 0}, {"uint8_t", "Int8", 'u', 0}, {"int16_t", "Int16", 's', 0},
    {"uint16_t", "Int16", 'u', 0}, {"bool", "Int1", 0, 0}, {"int32_t", "Int32", 0, 0}, {"uint32_t", "Int32", 0, 0},
    {"int64_t", "Int64", 0, 0}, {"int64_t", "Int64", 0, 0}, {"void *", "RawPointer", 0, 0},
    {"float", "FPIEEE32", 0, 'f'}, {"float", "FPIEEE32", 0, 'f'}, {"double", "FPIEEE64", 0, 'f'},
    {"double", "FPIEEE64", 0, 'f'}, {"__fp16", "FPIEEE16", 0, 'f'}, {"__int128", "Int128", 0, 0},
    {"float32x2_t", "Vec2xFPIEEE32", 0, 'v'}, {"float32x4_t", "Vec4xFPIEEE32", 0, 'v'},
    {"int64x2_t", "Vec2xInt64", 0, 'v'}, {"int8x8_t", "Vec8xInt8", 0, 'v'},
};
enum { SCALARS = sizeof(scalars) / sizeof(scalars[0]), RECORDS = 40 };

static bool wide(uint32_t vector) {
    const char *c = scalars[vector].c;
    return !strcmp(c, "float32x4_t") || !strcmp(c, "int64x2_t");
}

typedef struct { char path[64]; uint32_t scalar; } Leaf;
typedef struct { Leaf leaves[64]; uint32_t count; bool aligned; char lane; } Record;
static Record records[RECORDS];

static void record(uint32_t id) {
    Record *r = &records[id];
    uint32_t fields = 1 + rnd(5), same = rnd(3) ? SCALARS : 10 + rnd(SCALARS - 10);
    if (same == 15) same = 10;      /* no __int128 in groups of floating-point members */
    printf("struct %sS%u {", rnd(10) ? "" : "__attribute__((packed)) ", id);
    for (uint32_t i = 0; i < fields; ++i) {
        uint32_t length = rnd(4) ? 0 : 1 + rnd(3), nested = id && !rnd(4) ? rnd(id) : RECORDS;
        const char *align = rnd(24) ? "" : "_Alignas(16) ";
        if (nested < RECORDS && records[nested].count * (length ? length : 1) + r->count < 24 &&
            (same == SCALARS || records[nested].leaves[0].scalar == same)) {
            r->aligned |= *align || records[nested].aligned;
            printf(" %sstruct S%u f%u", align, nested, i);
            for (uint32_t k = 0; k < (length ? length : 1); ++k)
                for (uint32_t j = 0; j < records[nested].count; ++j) {
                    Leaf *l = &r->leaves[r->count++];
                    l->scalar = records[nested].leaves[j].scalar;
                    char at[16] = "";
                    if (length) snprintf(at, sizeof(at), "[%u]", k);
                    CHECK(snprintf(l->path, sizeof(l->path), "f%u%s.%s", i, at, records[nested].leaves[j].path) < 64);
                }
        } else {
            uint32_t s = same < SCALARS ? same : rnd(SCALARS);
            r->aligned |= *align != 0;
            printf(" %s%s f%u", align, scalars[s].c, i);
            for (uint32_t k = 0; k < (length ? length : 1); ++k) {
                Leaf *l = &r->leaves[r->count++];
                l->scalar = s;
                if (length) snprintf(l->path, sizeof(l->path), "f%u[%u]", i, k);
                else snprintf(l->path, sizeof(l->path), "f%u", i);
            }
        }
        if (length) printf("[%u]", length);
        printf(";");
    }
    printf(" };\nstatic const CallLeaf leaves%u[] = {", id);
    char lane = scalars[r->leaves[0].scalar].lane;
    for (uint32_t j = 0; j < r->count; ++j) {
        const Leaf *l = &r->leaves[j];
        printf(" {offsetof(struct S%u, %s), sizeof(%s)},", id, l->path, scalars[l->scalar].c);
        const Scalar *a = &scalars[l->scalar], *z = &scalars[r->leaves[0].scalar];
        /* Vectors of one size are of one kind, whatever their elements. */
        if (a->lane != z->lane || (lane == 'f' && strcmp(a->c, z->c)) ||
            (lane == 'v' && wide(l->scalar) != wide(r->leaves[0].scalar))) lane = 0;
    }
    r->lane = lane;
    printf(" };\nstatic const CallType record%u = {NULL, 0, sizeof(struct S%u), _Alignof(struct S%u), leaves%u, %u, %s};\n",
           id, id, id, id, r->count, lane == 'f' ? "'f'" : lane == 'v' ? "'v'" : "0");
}

typedef struct { bool record; uint32_t id; } Kind;
/* Callers and va_arg of the stock compiler look for an over-aligned group in different places. */
static Kind kind(bool promoted) {
    for (;;) {
        Kind k = {!rnd(3), 0};
        k.id = rnd(k.record ? RECORDS : SCALARS);
        if (promoted && k.record && records[k.id].aligned && records[k.id].lane) continue;
        if (promoted && !k.record && (scalars[k.id].sign || !strcmp(scalars[k.id].c, "bool") ||
            !strcmp(scalars[k.id].c, "float") || !strcmp(scalars[k.id].c, "__fp16"))) continue;
        return k;
    }
}
static void spell(Kind k) {
    if (k.record) printf("struct S%u", k.id);
    else printf("%s", scalars[k.id].c);
}
static void describe(Kind k) { printf(k.record ? "&record%u" : "&scalar%u", k.id); }


static void generate(uint32_t seed, uint32_t count) {
    state = seed * UINT64_C(0x9e3779b97f4a7c15) + 1;
    puts("#include \"calls.h\"\nstatic const CallLeaf whole[] = {{0, 1}, {0, 2}, {0, 4}, {0, 8}, {0, 16}};");
    for (uint32_t i = 0; i < SCALARS; ++i) {
        printf("static const CallType scalar%u = {\"%s\", ", i, scalars[i].builtin);
        if (scalars[i].sign) printf("'%c'", scalars[i].sign);
        else printf("0");
        printf(", sizeof(%s), _Alignof(%s), &whole[__builtin_ctz(sizeof(%s))], 1, 0};\n",
               scalars[i].c, scalars[i].c, scalars[i].c);
    }
    for (uint32_t i = 0; i < RECORDS; ++i) record(i);
    char (*forms)[96] = calloc(count, sizeof(*forms));
    CHECK(forms);
    for (uint32_t i = 0; i < count; ++i) {
        Kind params[16], result = kind(false);
        bool variadic = !rnd(4), gives = rnd(3) != 0;
        char form = "cccmb"[rnd(5)];
        uint32_t n = rnd(4) ? rnd(6) : 5 + rnd(10), fixed = n;
        if (variadic) { if (!n) n = 1; fixed = 1 + rnd(n); }
        for (uint32_t j = 0; j < n; ++j) params[j] = kind(j >= fixed);
        /* A last fixed parameter that promotion changes makes va_start undefined. */
        if (variadic) params[fixed - 1] = (Kind){false, 7};
        printf("static const CallType *const params%u[] = {", i);
        for (uint32_t j = 0; j < n; ++j) { if (j) printf(", "); describe(params[j]); }
        printf("%s};\nstatic ", n ? "" : "NULL");
        if (gives) spell(result);
        else printf("void");
        printf(" call%u(", i);
        if (form == 'm') printf("void *self, void *selector");
        if (form == 'b') printf("void *block");
        for (uint32_t j = 0; j < fixed; ++j) {
            if (j || form != 'c') printf(", ");
            spell(params[j]);
            printf(" p%u", j);
        }
        printf("%s) {\n", variadic ? ", ..." : !fixed && form == 'c' ? "void" : "");
        if (form == 'm') puts("    memcpy(call_seen[30], &self, 8); memcpy(call_seen[31], &selector, 8);");
        if (form == 'b') puts("    memcpy(call_seen[30], &block, 8);");
        if (variadic) printf("    va_list rest; va_start(rest, p%u);\n", fixed - 1);
        for (uint32_t j = 0; j < n; ++j) {
            if (j >= fixed) {
                printf("    ");
                spell(params[j]);
                printf(" p%u = va_arg(rest, ", j);
                spell(params[j]);
                puts(");");
            }
            printf("    memcpy(call_seen[%u], &p%u, sizeof(p%u));", j, j, j);
            if (!params[j].record && params[j].id < 5) printf(" call_wide[%u] = p%u;", j, j);
            puts("");
        }
        if (variadic) puts("    va_end(rest);");
        if (gives) {
            printf("    ");
            spell(result);
            puts(" out; memcpy(&out, call_give, sizeof(out)); return out;");
        }
        puts("}");
        char gives_type[24] = "NULL";
        if (gives) snprintf(gives_type, sizeof(gives_type), "&%s%u", result.record ? "record" : "scalar", result.id);
        int used = snprintf(forms[i], sizeof(forms[i]), "'%c', %s, %u, %u, %s", form, variadic ? "true" : "false",
                            fixed, n, gives_type);
        CHECK(used > 0 && used < 96);
    }
    puts("const CallCase call_cases[] = {");
    for (uint32_t i = 0; i < count; ++i)
        printf("    {(void (*)(void))call%u, %s, params%u},\n", i, forms[i], i);
    printf("};\nconst uint32_t call_case_count = %u;\n", count);
    free(forms);
}

/* ---- Caller ---- */

unsigned char call_seen[32][512], call_give[512];
long call_wide[32];

typedef struct { uint64_t x[10]; unsigned char q[8][16]; } Registers;
void call_with(Registers *r, void (*function)(void), const void *stack, size_t bytes);
__asm__(
    ".text\n.globl _call_with\n.p2align 2\n_call_with:\n"
    "  stp x29, x30, [sp, #-32]!\n  mov x29, sp\n  str x19, [sp, #16]\n"
    "  mov x19, x0\n  mov x16, x1\n  sub sp, sp, x3\n"
    "1: cbz x3, 2f\n  sub x3, x3, #8\n  ldr x9, [x2, x3]\n  str x9, [sp, x3]\n  b 1b\n"
    "2: ldp q0, q1, [x19, #80]\n  ldp q2, q3, [x19, #112]\n  ldp q4, q5, [x19, #144]\n  ldp q6, q7, [x19, #176]\n"
    "  ldp x0, x1, [x19]\n  ldp x2, x3, [x19, #16]\n  ldp x4, x5, [x19, #32]\n  ldp x6, x7, [x19, #48]\n"
    "  ldr x8, [x19, #64]\n  blr x16\n"
    "  stp x0, x1, [x19]\n  stp q0, q1, [x19, #80]\n  stp q2, q3, [x19, #112]\n"
    "  mov sp, x29\n  ldr x19, [sp, #16]\n  ldp x29, x30, [sp], #32\n  ret\n");

static void noise(void *p, size_t n) {
    for (unsigned char *b = p; n--; ++b) *b = (unsigned char)rnd(256);
}

static const Ty *type_of(OneCx *cx, const CallType *t, AbiForeignSlot *slot) {
    TlInfo info = fx_fixed(t->size, t->align);
    if (t->scalar) {
        slot->kind = t->sign == 's' ? ABI_F_SIGNED : t->sign == 'u' ? ABI_F_UNSIGNED : ABI_F_AUTO;
        return fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(t->scalar)}, info);
    }
    slot->kind = ABI_F_RECORD;
    if (t->lane) {
        uint32_t width = t->leaves[0].size;
        AbiPiece *lanes = ONE_NEW_N(cx->module->arena, AbiPiece, t->leaf_count);
        bool dense = width * t->leaf_count == t->size;
        for (uint32_t i = 0; i < t->leaf_count; ++i) {
            dense &= t->leaves[i].offset == i * width;
            lanes[i] = (AbiPiece){.offset = i * width, .size = (uint8_t)width, .width = (uint8_t)width,
                                  .cls = t->lane == 'f' ? ABI_FLOAT : ABI_VECTOR};
        }
        if (dense) *slot = (AbiForeignSlot){ABI_F_HOMOGENEOUS, lanes, t->leaf_count};
    }
    return fx_type(cx, (Ty){.kind = TY_NOMINAL, .as.nominal.decl = fx_decl(cx, DCL_STRUCT, "Record", 0, NULL)}, info);
}

/* Writes what a piece promises over the noise in a register or stack slot. */
static bool store(Registers *r, unsigned char *stack, uint32_t bytes, const AbiPiece *p, const AbiSpot *s,
                  const unsigned char *value) {
    unsigned char *to;
    switch (s->where) {
    case ABI_X: if (s->reg > 8 || (p->cls == ABI_PAIR && s->reg > 6)) return false; to = (unsigned char *)&r->x[s->reg]; break;
    case ABI_D: if (s->reg > 7) return false; to = r->q[s->reg]; break;
    case ABI_STACK: if (s->offset + p->width > bytes) return false; to = stack + s->offset; break;
    default: return false;
    }
    memcpy(to, value + p->offset, p->size);
    if (s->where != ABI_X || (!p->sign_extend && !p->zero_extend)) return true;
    int32_t wide = p->size == 1 ? (p->sign_extend ? (int8_t)value[0] : value[0]) : 0;
    if (p->size == 2) {
        uint16_t half;
        memcpy(&half, value, 2);
        wide = p->sign_extend ? (int16_t)half : half;
    }
    memcpy(to, &wide, 4);
    return true;
}

static bool same(const CallType *t, const unsigned char *a, const unsigned char *b) {
    for (uint32_t i = 0; i < t->leaf_count; ++i)
        if (memcmp(a + t->leaves[i].offset, b + t->leaves[i].offset, t->leaves[i].size)) return false;
    return true;
}
static void fill(const CallType *t, unsigned char *p) {
    noise(p, 512);
    if (t->scalar && !strcmp(t->scalar, "Int1")) p[0] &= 1;
}
static long widened(const CallType *t, const unsigned char *p) {
    int16_t half;
    memcpy(&half, p, 2);
    if (t->size == 1) return t->sign == 's' ? (int8_t)p[0] : p[0];
    return t->sign == 's' ? half : (uint16_t)half;
}

static const char *run(OneCx *cx, const CallCase *c, const AbiCall **plan) {
    IrSlotTy params[20], result = {.conv = IR_OUT_TRIVIAL};
    AbiForeignSlot slots[20] = {{.kind = ABI_F_AUTO}};
    AbiForeign foreign = {.params = slots};
    IrSig sig = {.rep = c->form == 'm' ? IR_REP_OBJC_METHOD : c->form == 'b' ? IR_REP_BLOCK : IR_REP_C,
                 .params = params, .param_count = c->count, .foreign = &foreign};
    for (uint32_t i = 0; i < c->count; ++i)
        params[i] = (IrSlotTy){.ty = type_of(cx, c->params[i], &slots[i]), .conv = IR_IN_TRIVIAL};
    if (c->form == 'm') params[sig.param_count++] = (IrSlotTy){.ty = ty_builtin(cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    if (c->result) {
        result.ty = type_of(cx, c->result, &foreign.result);
        sig.results = &result;
        sig.result_count = 1;
    }
    foreign.variadic = c->variadic;
    if (c->variadic) foreign.fixed_args = c->fixed + (c->form == 'm');
    const AbiCall *a = *plan = abi_call(cx, fx_sig(cx, &sig));
    if (!a) return "refused";

    static unsigned char values[20][512] __attribute__((aligned(16))), copies[20][512] __attribute__((aligned(16)));
    static unsigned char returned[512] __attribute__((aligned(16)));
    Registers r;
    noise(&r, sizeof(r));
    unsigned char *stack = malloc(a->stack_size + 16);
    CHECK(stack);
    noise(stack, a->stack_size);
    uint64_t block = 0x1122334455667788, selector = 0x99aabbccddeeff00;
    const char *why = NULL;
    for (uint32_t i = 0; i < sig.param_count; ++i) {
        if (i < c->count) fill(c->params[i], values[i]);
        else noise(values[i], 8);
    }
    for (uint32_t i = 0; i < a->arg_count && !why; ++i) {
        const AbiArg *arg = &a->args[i];
        const unsigned char *from = NULL;
        uint64_t word;
        switch (arg->kind) {
        case ABI_ARG_VALUE: from = values[arg->index]; break;
        case ABI_ARG_ADDRESS:
            memcpy(copies[arg->index], values[arg->index], 512);
            word = (uintptr_t)copies[arg->index];
            from = (unsigned char *)&word;
            break;
        case ABI_ARG_RESULT_ADDRESS: word = (uintptr_t)returned; from = (unsigned char *)&word; break;
        case ABI_ARG_SELECTOR: from = (unsigned char *)&selector; break;
        case ABI_ARG_BLOCK: from = (unsigned char *)&block; break;
        default: why = "argument kind"; break;
        }
        for (uint32_t j = 0; j < arg->count && !why; ++j)
            if (!store(&r, stack, a->stack_size, &arg->pieces[j], &arg->spots[j], from)) why = "place";
    }
    if (c->result) fill(c->result, call_give);
    if (!why) {
        call_with(&r, c->function, stack, a->stack_size);
        for (uint32_t i = 0; i < c->count && !why; ++i) {
            if (!same(c->params[i], call_seen[i], values[i])) why = "argument";
            bool small = c->params[i]->sign || (c->params[i]->scalar && !strcmp(c->params[i]->scalar, "Int1"));
            if (small && call_wide[i] != widened(c->params[i], values[i])) why = "extension of an argument";
        }
        if (c->form == 'm' && (memcmp(call_seen[30], values[c->count], 8) || memcmp(call_seen[31], &selector, 8))) why = "receiver";
        if (c->form == 'b' && memcmp(call_seen[30], &block, 8)) why = "block";
    }
    if (!why && c->result) {
        unsigned char got[512];
        const AbiResults *res = &a->results;
        if (res->indirect) memcpy(got, returned, sizeof(got));
        else noise(got, sizeof(got));
        for (uint32_t j = 0; !res->indirect && j < res->piece_count; ++j) {
            const AbiPiece *p = &res->pieces[j];
            const AbiSpot *s = &res->spots[j];
            if (s->reg > 3 || (s->where != ABI_X && s->where != ABI_D)) { why = "place of the result"; break; }
            const void *reg = s->where == ABI_X ? (const void *)&r.x[s->reg] : r.q[s->reg];
            memcpy(got + p->offset, reg, p->size);
            if ((p->sign_extend || p->zero_extend) && (int32_t)r.x[0] != (int32_t)widened(c->result, call_give))
                why = "extension of the result";
        }
        if (!why && !same(c->result, got, call_give)) why = "result";
    }
    free(stack);
    return why;
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "gen")) {
        generate((uint32_t)strtoul(argv[2], NULL, 10), (uint32_t)strtoul(argv[3], NULL, 10));
        return 0;
    }
    Arena module, file, scratch;
    arena_init(&module, 1 << 20);
    arena_init(&file, 65536);
    arena_init(&scratch, 65536);
    OneModule m = {.arena = &module};
    OneCx cx = {.module = &m, .arena = &file, .scratch = &scratch};
    state = 88172645463325252u;
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < call_case_count; ++i) {
        const AbiCall *plan = NULL;
        const char *why = run(&cx, &call_cases[i], &plan);
        if (!why) continue;
        if (++wrong > 20) continue;
        printf("call%u: %s\n", i, why);
        OneText text = {.arena = &scratch};
        if (plan) abi_print(&text, plan);
        if (plan) fputs(text.items, stdout);
    }
    printf("calls: %u made, %u different\n", call_case_count, wrong);
    arena_free(&scratch);
    arena_free(&file);
    arena_free(&module);
    return wrong != 0 || !call_case_count;
}
