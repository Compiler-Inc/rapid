#include "interp.h"

#include "tl.h"

#include <arm_neon.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Frame {
    Interp *in;
    const IrFunc *f;
    unsigned char **vals;                /* by value id */
    Arena memory;
} Frame;

static bool fail(Interp *in, const char *why) {
    if (!in->error) in->error = why;
    return false;
}

static uint32_t size_of(const Frame *fr, const IrValue *v) {
    return v->is_addr ? 8 : ty_is(v->ty, TY_LFUNC) ? 8 : tl_info(fr->f->module->cx, v->ty, NULL)->size;
}
static uint32_t type_size(const Frame *fr, const Ty *t) {
    return ty_is(t, TY_LFUNC) ? 8 : tl_info(fr->f->module->cx, t, NULL)->size;
}

static unsigned char *room(Frame *fr, const IrValue *v) {
    unsigned char *p = arena_alloc_zero(&fr->memory, 16 > size_of(fr, v) ? 16 : size_of(fr, v), 16);
    fr->vals[v->id] = p;
    return p;
}

static uint64_t bits_of(const Frame *fr, const IrValue *v) {
    uint64_t n = 0;
    memcpy(&n, fr->vals[v->id], size_of(fr, v) < 8 ? size_of(fr, v) : 8);
    return n;
}
static void *pointer_of(const Frame *fr, const IrValue *v) { return (void *)(uintptr_t)bits_of(fr, v); }
static void set_bits(Frame *fr, const IrValue *v, uint64_t n) {
    memcpy(room(fr, v), &n, size_of(fr, v) < 8 ? size_of(fr, v) : 8);
}
static int64_t signed_of(uint64_t v, uint32_t size) {
    uint32_t unused = 64 - size * 8;
    return (int64_t)(v << unused) >> unused;
}
static double float_of(const Frame *fr, const IrValue *v) {
    _Float16 h;
    float f;
    double d;
    uint32_t sz = size_of(fr, v);
    if (sz == 2) { memcpy(&h, fr->vals[v->id], 2); return (double)h; }
    if (sz == 4) { memcpy(&f, fr->vals[v->id], 4); return (double)f; }
    memcpy(&d, fr->vals[v->id], 8);
    return d;
}
static void set_float(Frame *fr, const IrValue *v, double d) {
    _Float16 h = (_Float16)d;
    float f = (float)d;
    uint32_t sz = size_of(fr, v);
    if (sz == 2) memcpy(room(fr, v), &h, 2);
    else if (sz == 4) memcpy(room(fr, v), &f, 4);
    else memcpy(room(fr, v), &d, 8);
}

/* ---- Counting ---- */

static bool is_counted(const Frame *fr, const Ty *t) {
    return !ty_is(t, TY_LFUNC) && !tl_class(fr->f->module->cx, t, NULL).trivial;
}
static bool count(Interp *in, void *object, int64_t by) {
    Object *o = object;
    if (!o) return true;
    if (o->magic != OBJECT_MAGIC || o->count <= 0) return fail(in, "an object that is gone or never was");
    o->count += by;
    return true;
}

/* ---- Builtin functions ---- */

typedef struct Name { char stem[40]; } Name;

static Name stem_of(StrView full) {
    static const char *const types[] = {"_Int", "_FPIEEE", "_Word", "_RawPointer"};
    Name n = {{0}};
    uint32_t end = full.len;
    for (uint32_t i = 0; i < full.len && end == full.len; i++)
        for (size_t t = 0; t < sizeof types / sizeof *types; t++)
            if (full.len - i >= strlen(types[t]) && memcmp(full.ptr + i, types[t], strlen(types[t])) == 0) end = i;
    memcpy(n.stem, full.ptr, end < sizeof n.stem - 1 ? end : sizeof n.stem - 1);
    return n;
}

static bool int_op(const char *op, uint32_t size, uint64_t a, uint64_t b, uint64_t *out) {
    int64_t x = signed_of(a, size), y = signed_of(b, size);
    uint32_t width = size * 8;
    if (strcmp(op, "add") == 0) *out = a + b;
    else if (strcmp(op, "sub") == 0) *out = a - b;
    else if (strcmp(op, "mul") == 0) *out = a * b;
    else if (strcmp(op, "sdiv") == 0) *out = y == 0 ? 0 : y == -1 ? 0 - a : (uint64_t)(x / y);       /* as arm64 does */
    else if (strcmp(op, "udiv") == 0) *out = b == 0 ? 0 : a / b;
    else if (strcmp(op, "srem") == 0) *out = y == 0 ? a : y == -1 ? 0 : (uint64_t)(x % y);
    else if (strcmp(op, "urem") == 0) *out = b == 0 ? a : a % b;
    else if (strcmp(op, "and") == 0) *out = a & b;
    else if (strcmp(op, "or") == 0) *out = a | b;
    else if (strcmp(op, "xor") == 0) *out = a ^ b;
    else if (strcmp(op, "shl") == 0) *out = a << (b % width);
    else if (strcmp(op, "lshr") == 0) *out = a >> (b % width);
    else if (strcmp(op, "ashr") == 0) *out = (uint64_t)(x >> (b % width));
    else return false;
    return true;
}

static bool int_compare(const char *op, uint32_t size, uint64_t a, uint64_t b, bool *out) {
    int64_t x = signed_of(a, size), y = signed_of(b, size);
    if (strcmp(op, "eq") == 0) *out = a == b;
    else if (strcmp(op, "ne") == 0) *out = a != b;
    else if (strcmp(op, "slt") == 0) *out = x < y;
    else if (strcmp(op, "sle") == 0) *out = x <= y;
    else if (strcmp(op, "sgt") == 0) *out = x > y;
    else if (strcmp(op, "sge") == 0) *out = x >= y;
    else if (strcmp(op, "ult") == 0) *out = a < b;
    else if (strcmp(op, "ule") == 0) *out = a <= b;
    else if (strcmp(op, "ugt") == 0) *out = a > b;
    else if (strcmp(op, "uge") == 0) *out = a >= b;
    else return false;
    return true;
}

static bool float_compare(const char *op, double a, double b, bool *out) {
    const bool uno = isnan(a) || isnan(b);
    if (strcmp(op, "oeq") == 0) *out = a == b;
    else if (strcmp(op, "une") == 0) *out = a != b;
    else if (strcmp(op, "olt") == 0) *out = a < b;
    else if (strcmp(op, "ole") == 0) *out = a <= b;
    else if (strcmp(op, "ogt") == 0) *out = a > b;
    else if (strcmp(op, "oge") == 0) *out = a >= b;
    else if (strcmp(op, "one") == 0) *out = !uno && a != b;
    else if (strcmp(op, "ord") == 0) *out = !uno;
    else if (strcmp(op, "uno") == 0) *out = uno;
    else if (strcmp(op, "ueq") == 0) *out = uno || a == b;
    else if (strcmp(op, "ult") == 0) *out = uno || a < b;
    else if (strcmp(op, "ule") == 0) *out = uno || a <= b;
    else if (strcmp(op, "ugt") == 0) *out = uno || a > b;
    else if (strcmp(op, "uge") == 0) *out = uno || a >= b;
    else return false;
    return true;
}

static bool float_op(Frame *fr, const char *op, const IrInst *i) {
    const IrValue *r = i->results[0];
    double v[3] = {0};
    for (uint32_t n = 0; n < i->operand_count && n < 3; n++) v[n] = float_of(fr, i->operands[n]);
    uint32_t rsz = size_of(fr, r);
    bool half = rsz == 2, one = rsz == 4;               /* one rounding only */
    if (strcmp(op, "fadd") == 0)
        set_float(fr, r, half ? (double)((_Float16)v[0] + (_Float16)v[1]) : one ? (double)((float)v[0] + (float)v[1]) : v[0] + v[1]);
    else if (strcmp(op, "fsub") == 0)
        set_float(fr, r, half ? (double)((_Float16)v[0] - (_Float16)v[1]) : one ? (double)((float)v[0] - (float)v[1]) : v[0] - v[1]);
    else if (strcmp(op, "fmul") == 0)
        set_float(fr, r, half ? (double)((_Float16)v[0] * (_Float16)v[1]) : one ? (double)((float)v[0] * (float)v[1]) : v[0] * v[1]);
    else if (strcmp(op, "fdiv") == 0)
        set_float(fr, r, half ? (double)((_Float16)v[0] / (_Float16)v[1]) : one ? (double)((float)v[0] / (float)v[1]) : v[0] / v[1]);
    else if (strcmp(op, "frem") == 0) set_float(fr, r, one ? (double)fmodf((float)v[0], (float)v[1]) : fmod(v[0], v[1]));
    else if (strcmp(op, "fneg") == 0) set_float(fr, r, -v[0]);
    else if (strcmp(op, "int_fabs") == 0) set_float(fr, r, fabs(v[0]));
    else if (strcmp(op, "int_sqrt") == 0) set_float(fr, r, one ? (double)sqrtf((float)v[0]) : sqrt(v[0]));
    else if (strcmp(op, "int_trunc") == 0) set_float(fr, r, trunc(v[0]));
    else if (strcmp(op, "int_floor") == 0) set_float(fr, r, floor(v[0]));
    else if (strcmp(op, "int_ceil") == 0) set_float(fr, r, ceil(v[0]));
    else if (strcmp(op, "int_round") == 0) set_float(fr, r, one ? (double)roundf((float)v[0]) : round(v[0]));
    else if (strcmp(op, "int_rint") == 0) set_float(fr, r, one ? (double)rintf((float)v[0]) : rint(v[0]));
    else if (strcmp(op, "int_nearbyint") == 0) set_float(fr, r, one ? (double)nearbyintf((float)v[0]) : nearbyint(v[0]));
    else if (strcmp(op, "int_copysign") == 0) set_float(fr, r, one ? (double)copysignf((float)v[0], (float)v[1]) : copysign(v[0], v[1]));
    else if (strcmp(op, "int_sin") == 0) set_float(fr, r, one ? (double)sinf((float)v[0]) : sin(v[0]));
    else if (strcmp(op, "int_cos") == 0) set_float(fr, r, one ? (double)cosf((float)v[0]) : cos(v[0]));
    else if (strcmp(op, "int_exp") == 0) set_float(fr, r, one ? (double)expf((float)v[0]) : exp(v[0]));
    else if (strcmp(op, "int_exp2") == 0) set_float(fr, r, one ? (double)exp2f((float)v[0]) : exp2(v[0]));
    else if (strcmp(op, "int_log") == 0) set_float(fr, r, one ? (double)logf((float)v[0]) : log(v[0]));
    else if (strcmp(op, "int_log2") == 0) set_float(fr, r, one ? (double)log2f((float)v[0]) : log2(v[0]));
    else if (strcmp(op, "int_log10") == 0) set_float(fr, r, one ? (double)log10f((float)v[0]) : log10(v[0]));
    else if (strcmp(op, "int_maxnum") == 0) set_float(fr, r, vget_lane_f64(vmaxnm_f64(vdup_n_f64(v[0]), vdup_n_f64(v[1])), 0));
    else if (strcmp(op, "int_minnum") == 0) set_float(fr, r, vget_lane_f64(vminnm_f64(vdup_n_f64(v[0]), vdup_n_f64(v[1])), 0));
    else if (strcmp(op, "int_aarch64_neon_frecpe") == 0) set_float(fr, r, one ? (double)vrecpes_f32((float)v[0]) : vrecped_f64(v[0]));
    else if (strcmp(op, "int_aarch64_neon_frecps") == 0)
        set_float(fr, r, one ? (double)vrecpss_f32((float)v[0], (float)v[1]) : vrecpsd_f64(v[0], v[1]));
    else if (strcmp(op, "int_aarch64_neon_frsqrte") == 0) set_float(fr, r, one ? (double)vrsqrtes_f32((float)v[0]) : vrsqrted_f64(v[0]));
    else if (strcmp(op, "int_aarch64_neon_frsqrts") == 0)
        set_float(fr, r, one ? (double)vrsqrtss_f32((float)v[0], (float)v[1]) : vrsqrtsd_f64(v[0], v[1]));
    else if (strcmp(op, "int_fma") == 0)
        set_float(fr, r, one ? (double)fmaf((float)v[0], (float)v[1], (float)v[2]) : fma(v[0], v[1], v[2]));
    else if (strcmp(op, "fpext") == 0 || strcmp(op, "fptrunc") == 0) set_float(fr, r, v[0]);
    else return false;
    return true;
}

/* A float outside of the range is undefined in C; both sides then do what the machine does. */
static uint64_t to_int(double d, bool is_signed, uint32_t size) {
    double top = ldexp(1, (int)size * 8 - is_signed), bottom = is_signed ? -top : 0;
    if (isnan(d)) return 0;
    d = trunc(d);
    if (is_signed) return d >= top ? (UINT64_C(1) << (size * 8 - 1)) - 1 : d < bottom ? UINT64_C(1) << (size * 8 - 1)
                                                                                     : (uint64_t)(int64_t)d;
    return d <= 0 ? 0 : d >= top ? UINT64_MAX >> (64 - size * 8) : (uint64_t)d;
}

static uint64_t counted(const char *op, uint64_t v, uint32_t size) {
    uint32_t n = 0, width = size * 8;
    if (strcmp(op, "int_ctpop") == 0) { for (; v; v &= v - 1) n++; return n; }
    if (strcmp(op, "int_ctlz") == 0) { while (n < width && !(v >> (width - 1 - n) & 1)) n++; return n; }
    while (n < width && !(v >> n & 1)) n++;
    return n;
}

static bool memory_op(Frame *fr, const char *op, const IrInst *i) {
    void *to = pointer_of(fr, i->operands[0]);
    const void *from = pointer_of(fr, i->operands[1]);
    size_t n = (size_t)bits_of(fr, i->operands[2]);
    if (strcmp(op, "int_memcpy") == 0) memcpy(to, from, n);
    else memmove(to, from, n);
    return true;
}

static bool overflow_op(Frame *fr, const char *op, uint32_t size, uint64_t a, uint64_t b, const IrValue *r) {
    bool is_signed = op[0] == 's', ov = false;
    uint64_t res = 0;
    if (strcmp(op + 1, "add_with_overflow") == 0) {
        if (is_signed) {
            if (size == 1) { int8_t v; ov = __builtin_add_overflow((int8_t)a, (int8_t)b, &v); res = (uint8_t)v; }
            else if (size == 2) { int16_t v; ov = __builtin_add_overflow((int16_t)a, (int16_t)b, &v); res = (uint16_t)v; }
            else if (size == 4) { int32_t v; ov = __builtin_add_overflow((int32_t)a, (int32_t)b, &v); res = (uint32_t)v; }
            else { int64_t v; ov = __builtin_add_overflow((int64_t)a, (int64_t)b, &v); res = (uint64_t)v; }
        } else {
            if (size == 1) { uint8_t v; ov = __builtin_add_overflow((uint8_t)a, (uint8_t)b, &v); res = v; }
            else if (size == 2) { uint16_t v; ov = __builtin_add_overflow((uint16_t)a, (uint16_t)b, &v); res = v; }
            else if (size == 4) { uint32_t v; ov = __builtin_add_overflow((uint32_t)a, (uint32_t)b, &v); res = v; }
            else { uint64_t v; ov = __builtin_add_overflow(a, b, &v); res = v; }
        }
    } else if (strcmp(op + 1, "sub_with_overflow") == 0) {
        if (is_signed) {
            if (size == 1) { int8_t v; ov = __builtin_sub_overflow((int8_t)a, (int8_t)b, &v); res = (uint8_t)v; }
            else if (size == 2) { int16_t v; ov = __builtin_sub_overflow((int16_t)a, (int16_t)b, &v); res = (uint16_t)v; }
            else if (size == 4) { int32_t v; ov = __builtin_sub_overflow((int32_t)a, (int32_t)b, &v); res = (uint32_t)v; }
            else { int64_t v; ov = __builtin_sub_overflow((int64_t)a, (int64_t)b, &v); res = (uint64_t)v; }
        } else {
            if (size == 1) { uint8_t v; ov = __builtin_sub_overflow((uint8_t)a, (uint8_t)b, &v); res = v; }
            else if (size == 2) { uint16_t v; ov = __builtin_sub_overflow((uint16_t)a, (uint16_t)b, &v); res = v; }
            else if (size == 4) { uint32_t v; ov = __builtin_sub_overflow((uint32_t)a, (uint32_t)b, &v); res = v; }
            else { uint64_t v; ov = __builtin_sub_overflow(a, b, &v); res = v; }
        }
    } else if (strcmp(op + 1, "mul_with_overflow") == 0) {
        if (is_signed) {
            if (size == 1) { int8_t v; ov = __builtin_mul_overflow((int8_t)a, (int8_t)b, &v); res = (uint8_t)v; }
            else if (size == 2) { int16_t v; ov = __builtin_mul_overflow((int16_t)a, (int16_t)b, &v); res = (uint16_t)v; }
            else if (size == 4) { int32_t v; ov = __builtin_mul_overflow((int32_t)a, (int32_t)b, &v); res = (uint32_t)v; }
            else { int64_t v; ov = __builtin_mul_overflow((int64_t)a, (int64_t)b, &v); res = (uint64_t)v; }
        } else {
            if (size == 1) { uint8_t v; ov = __builtin_mul_overflow((uint8_t)a, (uint8_t)b, &v); res = v; }
            else if (size == 2) { uint16_t v; ov = __builtin_mul_overflow((uint16_t)a, (uint16_t)b, &v); res = v; }
            else if (size == 4) { uint32_t v; ov = __builtin_mul_overflow((uint32_t)a, (uint32_t)b, &v); res = v; }
            else { uint64_t v; ov = __builtin_mul_overflow(a, b, &v); res = v; }
        }
    } else {
        return false;
    }
    unsigned char *dst = room(fr, r);
    memcpy(dst, &res, size);
    dst[size] = ov ? 1 : 0;
    return true;
}

static bool run_builtin(Frame *fr, const IrInst *i) {
    Name name = stem_of(i->at.text);
    const char *op = name.stem;
    if (strcmp(op, "int_trap") == 0) { fr->in->trapped = true; return false; }
    if (strcmp(op, "int_memcpy") == 0 || strcmp(op, "int_memmove") == 0) return memory_op(fr, op, i);
    const IrValue *r = i->results[0], *a = i->operands[0];
    uint32_t from = size_of(fr, a), to = size_of(fr, r);
    uint64_t x = bits_of(fr, a), y = i->operand_count > 1 ? bits_of(fr, i->operands[1]) : 0, out;
    bool yes;
    if ((op[0] == 's' || op[0] == 'u') && overflow_op(fr, op, from, x, y, r)) return true;
    if (float_op(fr, op, i)) return true;
    if (int_op(op, from, x, y, &out)) {
        if (sv_eq_cstr(a->ty->as.builtin, "Int1")) out &= 1;
        set_bits(fr, r, out);
        return true;
    }
    if (strncmp(op, "cmp_", 4) == 0 && int_compare(op + 4, from, x, y, &yes)) { set_bits(fr, r, yes); return true; }
    if (strncmp(op, "fcmp_", 5) == 0 && float_compare(op + 5, float_of(fr, a), float_of(fr, i->operands[1]), &yes)) {
        set_bits(fr, r, yes);
        return true;
    }
    if (strcmp(op, "trunc") == 0 && sv_eq_cstr(r->ty->as.builtin, "Int1")) set_bits(fr, r, x & 1);
    else if (strcmp(op, "trunc") == 0 || strcmp(op, "zext") == 0 || strcmp(op, "truncOrBitCast") == 0 ||
             strcmp(op, "ptrtoint") == 0 || strcmp(op, "inttoptr") == 0) set_bits(fr, r, x);
    else if (strcmp(op, "sext") == 0 || strcmp(op, "sextOrBitCast") == 0) set_bits(fr, r, (uint64_t)signed_of(x, from));
    else if (strcmp(op, "sitofp") == 0)
        set_float(fr, r, to == 4 ? (double)(float)signed_of(x, from) : (double)signed_of(x, from));
    else if (strcmp(op, "uitofp") == 0) set_float(fr, r, to == 4 ? (double)(float)x : (double)x);
    else if (strcmp(op, "fptosi") == 0) set_bits(fr, r, to_int(float_of(fr, a), true, to));
    else if (strcmp(op, "fptoui") == 0) set_bits(fr, r, to_int(float_of(fr, a), false, to));
    else if (strcmp(op, "int_bswap") == 0) set_bits(fr, r, __builtin_bswap64(x) >> (64 - from * 8));
    else if (strcmp(op, "int_ctpop") == 0 || strcmp(op, "int_ctlz") == 0 || strcmp(op, "int_cttz") == 0)
        set_bits(fr, r, counted(op, x, from));
    else return fail(fr->in, one_printf(fr->f->module->cx->arena, "builtin %s", op));
    return true;
}

/* ---- Instructions ---- */

static bool apply(Frame *fr, const IrInst *i) {
    const IrFunc *callee = pointer_of(fr, i->operands[0]);
    uint32_t n = i->operand_count - 1;
    void **args = arena_alloc_zero(&fr->memory, (n + 1) * sizeof *args, 8);
    for (uint32_t a = 0; a < n; a++) args[a] = fr->vals[i->operands[a + 1]->id];
    void *result = i->result_count ? room(fr, i->results[0]) : NULL;
    if (callee->blocks.count) return interp_run(fr->in, callee, args, result);
    HostFunc host = fr->in->find(callee->symbol);
    if (!host) return fail(fr->in, "a function that this machine does not have");
    host(result, args);
    return true;
}

static bool struct_op(Frame *fr, const IrInst *i) {    /* of one field */
    if (i->operand_count != 1 || i->result_count != 1) return fail(fr->in, "a struct with several fields");
    memcpy(room(fr, i->results[0]), fr->vals[i->operands[0]->id], size_of(fr, i->results[0]));
    return true;
}

static uint64_t parse_int(StrView s) {
    char text[32] = {0};
    memcpy(text, s.ptr, s.len < 31 ? s.len : 31);
    return text[0] == '-' ? (uint64_t)strtoll(text, NULL, 10) : strtoull(text, NULL, 10);
}

static bool load_or_store(Frame *fr, const IrInst *i) {
    bool stores = i->op == IR_STORE_OP;
    const IrValue *v = stores ? i->operands[0] : i->results[0];
    char *at = pointer_of(fr, i->operands[stores ? 1 : 0]);
    uint32_t size = type_size(fr, v->ty);
    if (stores) { memcpy(at, fr->vals[v->id], size); return true; }
    memcpy(room(fr, v), at, size);
    return !(i->at.flags & IR_F_COPY) || !is_counted(fr, v->ty) || count(fr->in, pointer_of(fr, v), 1);
}

static bool step(Frame *fr, const IrInst *i) {
    Interp *in = fr->in;
    const IrValue *r = i->result_count ? i->results[0] : NULL, *a = i->operand_count ? i->operands[0] : NULL;
    switch (i->op) {
    case IR_ALLOC_STACK_OP: {
        uint32_t size = type_size(fr, r->ty);
        void *p = malloc(size ? size : 1);
        if (!p) return fail(in, "out of memory");
        memset(p, 0xa5, size ? size : 1);
        in->stack++;
        set_bits(fr, r, (uintptr_t)p);
        return true;
    }
    case IR_DEALLOC_STACK_OP: free(pointer_of(fr, a)); in->stack--; return true;
    case IR_LOAD_OP: case IR_STORE_OP: return load_or_store(fr, i);
    case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: set_bits(fr, r, bits_of(fr, a)); return true;
    case IR_INDEX_RAW_POINTER_OP: set_bits(fr, r, bits_of(fr, a) + bits_of(fr, i->operands[1])); return true;
    case IR_INTEGER_LITERAL_OP: {
        uint64_t v = parse_int(i->at.text);
        set_bits(fr, r, sv_eq_cstr(r->ty->as.builtin, "Int1") ? v & 1 : v);
        return true;
    }
    case IR_FLOAT_LITERAL_OP: set_bits(fr, r, i->at.number); return true;
    case IR_STRING_LITERAL_OP: set_bits(fr, r, (uintptr_t)arena_copy_bytes(&fr->memory, i->at.text.ptr, i->at.text.len)); return true;
    case IR_GLOBAL_ADDR_OP: {
        void *data = in->data ? in->data(i->at.global->symbol) : NULL;
        set_bits(fr, r, (uintptr_t)data);
        return data || fail(in, "a variable that this machine does not have");
    }
    case IR_FUNCTION_REF_OP: set_bits(fr, r, (uintptr_t)i->at.func); return true;
    case IR_UNDEF_OP: room(fr, r); return true;
    case IR_STRUCT_OP: case IR_DESTRUCTURE_STRUCT_OP: return struct_op(fr, i);
    case IR_DESTRUCTURE_TUPLE_OP: {
        uint32_t off = 0;
        for (uint32_t k = 0; k < i->result_count; k++) {
            uint32_t sz = size_of(fr, i->results[k]);
            uint32_t al = tl_info(fr->f->module->cx, i->results[k]->ty, NULL)->align;
            if (al > 1) off = (off + al - 1) / al * al;
            memcpy(room(fr, i->results[k]), fr->vals[a->id] + off, sz);
            off += sz;
        }
        return true;
    }
    case IR_BUILTIN_OP: return run_builtin(fr, i);
    case IR_APPLY_OP: return apply(fr, i);
    case IR_COPY_VALUE_OP:
        memcpy(room(fr, r), fr->vals[a->id], size_of(fr, r));
        return count(in, pointer_of(fr, a), 1);
    case IR_DESTROY_VALUE_OP: return count(in, pointer_of(fr, a), -1);
    case IR_DESTROY_ADDR_OP: return !is_counted(fr, a->ty) || count(in, *(void **)pointer_of(fr, a), -1);
    default: return fail(in, ir_op_info[i->op].name);
    }
}

static const IrBlock *take_edge(Frame *fr, const IrInst *i, uint32_t which) {
    const IrSucc *s = &i->at.succs[which];
    unsigned char *moved[4];
    if (s->count > 4) { fail(fr->in, "many values along an edge"); return NULL; }
    for (uint32_t n = 0; n < s->count; n++) moved[n] = fr->vals[i->operands[s->first + n]->id];
    for (uint32_t n = 0; n < s->count; n++) fr->vals[s->block->params.items[n]->id] = moved[n];
    return s->block;
}

static bool run_blocks(Frame *fr, void *result) {
    const IrBlock *b = fr->f->blocks.items[0];
    while (b) {
        const IrBlock *next = NULL;
        for (const IrInst *i = b->first; i; i = i->next) {
            if (++fr->in->steps > fr->in->max_steps) return fail(fr->in, "runs too long");
            if (i->op == IR_RETURN_OP) {
                if (i->operand_count) memcpy(result, fr->vals[i->operands[0]->id], size_of(fr, i->operands[0]));
                return true;
            }
            if (i->op == IR_UNREACHABLE_OP) { fr->in->trapped = true; return false; }
            if (i->op == IR_BR_OP) next = take_edge(fr, i, 0);
            else if (i->op == IR_COND_BR_OP) next = take_edge(fr, i, bits_of(fr, i->operands[0]) & 1 ? 0 : 1);
            else if (!step(fr, i)) return false;
        }
        if (!next) return fail(fr->in, "a block without an end");
        b = next;
    }
    return false;
}

bool interp_run(Interp *in, const IrFunc *f, void **args, void *result) {
    Frame fr = {.in = in, .f = f};
    if (++in->depth > 200) return fail(in, "calls too deep");
    arena_init(&fr.memory, 0);
    fr.vals = arena_alloc_zero(&fr.memory, (f->value_count + 1) * sizeof *fr.vals, 8);
    const IrBlock *entry = f->blocks.items[0];
    for (uint32_t i = 0; i < entry->params.count; i++) {
        const IrValue *p = entry->params.items[i];
        memcpy(room(&fr, p), args[i], size_of(&fr, p));
    }
    bool ok = run_blocks(&fr, result);
    arena_free(&fr.memory);
    in->depth--;
    return ok;
}
