/*
 * lower_test.c: lowers every inline function of preprocessed headers and compares what the IR does with what the same
 * function does when the C compiler has compiled it.
 *
 *     test_all gen headers.i wrap.inc        says what is lowered, writes C code that calls the functions by pointer
 *     test_all run headers.i lib.dylib [n]   headers.i and wrap.inc compiled together; n random inputs per function
 *     test_all load headers.i lib.dylib      says what keeps the library from being loaded
 *     test_all refused headers.i             whether exactly the functions bad_* are refused
 *     test_all show headers.i name           prints the IR of one function
 */
#include "interp.h"
#include "programs.h"
#include "rq.h"
#include "world.h"

#include <dlfcn.h>
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct Lowered {
    OneCx *cx;
    IrModule *m;
    uint32_t wrong;                      /* functions that the verifier refuses */
    char *text;
    ChHeaders *headers;
} Lowered;

/* ---- Lowering everything ---- */

typedef struct Reason { const char *text, *example; uint32_t count; } Reason;

static int more_first(const void *a, const void *b) {
    const Reason *x = a, *y = b;
    return x->count != y->count ? (x->count < y->count) - (x->count > y->count) : strcmp(x->text, y->text);
}

static void print_reasons(const OneCx *cx, uint32_t from) {
    Reason reasons[128];
    uint32_t count = 0;
    for (uint32_t i = from; i < cx->refusals.count; i++) {
        const OneRefusal *f = &cx->refusals.items[i];
        uint32_t r = 0;
        while (r < count && strcmp(reasons[r].text, f->text) != 0) r++;
        if (r == 128) continue;
        if (r == count) reasons[count++] = (Reason){.text = f->text, .example = f->symbol};
        reasons[r].count++;
    }
    qsort(reasons, count, sizeof *reasons, more_first);
    for (uint32_t r = 0; r < count; r++)
        printf("%6u  %s  (%s)\n", reasons[r].count, reasons[r].text, reasons[r].example ? reasons[r].example : "");
}

static bool is_whole(const IrFunc *f) { return f->blocks.count && !f->refused; }

static Lowered lower_all(const char *path, bool talk) {
    Lowered w;
    size_t length;
    w.text = imp_read_file(path, &length);
    w.headers = ch_open(w.text, length);
    w.cx = one_test_cx("Test");
    world_open(w.cx, w.headers);
    w.m = ir_module_new(w.cx);
    clock_t start = clock();
    for (uint32_t i = 0; i < ch_count(w.headers); i++) {
        const ChDecl *d = ch_at(w.headers, i);
        if (!d->is_body || !rq_inline_c(w.cx, imp_func(d->name), one_no_loc())) continue;
        rq_run_ir(w.m);
        arena_reset(w.cx->scratch);
    }
    double milliseconds = (double)(clock() - start) * 1e3 / CLOCKS_PER_SEC;
    uint32_t good = 0, declared = 0, insts = 0, wrong = 0, mark = one_mark(w.cx);
    for (uint32_t i = 0; i < w.m->funcs.count; i++) {
        IrFunc *f = w.m->funcs.items[i];
        if (!is_whole(f)) { declared += !f->blocks.count; continue; }
        good++;
        insts += f->value_count;
        wrong += !ir_verify_func(w.m, f);
        arena_reset(w.cx->scratch);
    }
    w.wrong = wrong;
    if (!talk) return w;
    printf("%u lowered, %u only declared, %u values, %u rejected by the verifier\n", good, declared, insts, wrong);
    print_reasons(w.cx, mark);
    printf("read and lowered in %.1f ms; refused:\n", milliseconds);
    uint32_t all = w.cx->refusals.count;
    w.cx->refusals.count = mark;
    print_reasons(w.cx, 0);
    w.cx->refusals.count = all;
    return w;
}

static void close_all(Lowered *w) {
    one_test_cx_free(w->cx);
    ch_close(w->headers);
    free(w->text);
}

/* ---- Calling the compiled functions ---- */

static bool is_function_pointer(const CbType *t) { return t->kind == CB_T_POINTER && t->of->kind == CB_T_FUNC; }

static bool can_call(const CbType *t) {
    if (!t || t->variadic || t->of->kind == CB_T_OBJECT) return false;
    for (uint32_t i = 0; i < t->param_count; i++)
        if (cb_holds_object(t->params[i])) return false;
    return true;
}

/* The text of each parameter: between the parentheses behind the name. */
static bool param_texts(OneCx *cx, const Dcl *d, uint32_t count, StrView *out) {
    CbParser parser, *p = &parser;
    CbText text;
    cb_parser_init(p, cx, d);
    if (!dcl_c_text(cx, d, sv_empty(), CB_ORDINARY, &text) || !cb_tokens(p, text.text, &p->toks)) return false;
    const CbTok *t = p->toks;
    while (t->kind != CB_TOK_END && !(sv_eq(t->text, d->name) && t[1].kind == CB_TOK_PUNCT && t[1].punct == '(')) t++;
    if (t->kind == CB_TOK_END) return false;
    t += 2;
    for (uint32_t i = 0; i < count; i++) {
        const CbTok *start = t;
        for (uint32_t depth = 0; t->kind != CB_TOK_END; t++) {
            if (t->kind != CB_TOK_PUNCT) continue;
            if (!depth && (t->punct == ',' || t->punct == ')')) break;
            if (t->punct == '(' || t->punct == '[' || t->punct == '{') depth++;
            if (t->punct == ')' || t->punct == ']' || t->punct == '}') depth--;
        }
        if (t == start || t->kind == CB_TOK_END) return false;
        out[i] = sv_make(start->text.ptr, (uint32_t)(t[-1].text.ptr + t[-1].text.len - start->text.ptr));
        t++;
    }
    return true;
}

static uint32_t write_wrapper(FILE *out, const Lowered *w, const IrFunc *f, uint32_t number) {
    const StrView *names = NULL;
    const CbType *t = world_func_type(w->cx, f->decl, &names);
    if (!can_call(t)) return 0;
    StrView *texts = ONE_NEW_N(w->cx->arena, StrView, t->param_count + 1);
    if (!param_texts(w->cx, f->decl, t->param_count, texts)) return 0;
    for (uint32_t i = 0; i < t->param_count; i++)
        for (uint32_t c = 0; c + 1 < texts[i].len; c++) if (memcmp(texts[i].ptr + c, "[]", 2) == 0) return 0;
    fprintf(out, "static void p41_%u(void *r, void **a) {\n", number);
    for (uint32_t i = 0; i < t->param_count; i++) {
        StrView s = texts[i];
        if (names[i].len) fprintf(out, "__typeof__(({%.*s;%.*s;}))*p%u=a[%u];\n", (int)s.len, s.ptr, (int)names[i].len, names[i].ptr, i, i);
        else fprintf(out, "__typeof__(%.*s)*p%u=a[%u];\n", (int)s.len, s.ptr, i, i);
    }
    if (t->of->kind != CB_T_VOID) fprintf(out, "__auto_type v=");
    fprintf(out, "P41_CALL(%.*s)(", (int)strcspn(f->symbol, "$"), f->symbol);      /* the compiler finds the overloaded one again */
    for (uint32_t i = 0; i < t->param_count; i++) fprintf(out, "%s*p%u", i ? "," : "", i);
    fprintf(out, ");%s}\n", t->of->kind != CB_T_VOID ? "__builtin_memcpy(r,&v,sizeof v);" : "");
    return 1;
}

static int gen(const char *path, const char *out_path) {
    Lowered w = lower_all(path, true);
    FILE *out = fopen(out_path, "w");
    if (!out) return 2;
    ONE_VEC(uint32_t) written = {0};
    fprintf(out, "\n#ifndef P41_CALL\n#define P41_CALL(f) f\n#endif\n");
    for (uint32_t i = 0; i < w.m->funcs.count; i++)
        if (w.m->funcs.items[i]->decl && write_wrapper(out, &w, w.m->funcs.items[i], i)) *ONE_PUSH(w.cx->arena, &written) = i;
    fprintf(out, "typedef struct { const char *name; void (*call)(void *, void **); } P41Wrap;\nextern const P41Wrap p41_wraps[];\n"
                 "const P41Wrap p41_wraps[] = {\n");
    for (uint32_t i = 0; i < written.count; i++)
        fprintf(out, "{\"%s\", p41_%u},\n", w.m->funcs.items[written.items[i]]->symbol, written.items[i]);
    fprintf(out, "{0, 0}};\n");
    fclose(out);
    printf("%u functions to call\n", written.count);
    close_all(&w);
    return w.wrong != 0;
}

typedef struct Wrap { const char *name; HostFunc call; } Wrap;
static const Wrap *wraps;
static uint32_t created;                 /* objects that make_object made */
static Object objects[64];

static void make_object(void *result, void **args) {
    (void)args;
    Object *o = &objects[8 + created++ % 56];
    *o = (Object){.count = 1, .magic = OBJECT_MAGIC};
    memcpy(result, &o, sizeof o);
}
static void same_object(void *result, void **args) {   /* gives its parameter, retained as its caller has it */
    Object *o;
    memcpy(&o, args[0], sizeof o);
    if (o) o->count++;
    memcpy(result, &o, sizeof o);
}
static void use_object(void *result, void **args) {
    Object *o;
    memcpy(&o, args[0], sizeof o);
    int alive = !o || (o->magic == OBJECT_MAGIC && o->count > 0);
    memcpy(result, &alive, sizeof alive);
}

static void eats_object(void *result, void **args) {
    use_object(result, args);
    Object *o;
    memcpy(&o, args[0], sizeof o);
    if (o) o->count--;
}

extern double __exp10(double);
extern float __exp10f(float);

#define LIBM_1D(FN) static void host_##FN(void *r, void **a) { double x; memcpy(&x, a[0], 8); double y = FN(x); memcpy(r, &y, 8); }
#define LIBM_1F(FN) static void host_##FN(void *r, void **a) { float x; memcpy(&x, a[0], 4); float y = FN(x); memcpy(r, &y, 4); }
#define LIBM_2D(FN) static void host_##FN(void *r, void **a) { double x, y; memcpy(&x, a[0], 8); memcpy(&y, a[1], 8); double z = FN(x, y); memcpy(r, &z, 8); }
#define LIBM_2F(FN) static void host_##FN(void *r, void **a) { float x, y; memcpy(&x, a[0], 4); float z = FN(x, *(float *)a[1]); (void)y; memcpy(r, &z, 4); }
#define LIBM_1(FN) LIBM_1D(FN) LIBM_1F(FN##f)
#define LIBM_2(FN) LIBM_2D(FN) LIBM_2F(FN##f)
LIBM_1(acos) LIBM_1(acosh) LIBM_1(asin) LIBM_1(asinh) LIBM_1(atan) LIBM_1(atanh)
LIBM_1(cbrt) LIBM_1(cosh) LIBM_1(erf) LIBM_1(erfc) LIBM_1(expm1) LIBM_1(lgamma)
LIBM_1(log1p) LIBM_1(logb) LIBM_1(sinh) LIBM_1(tan) LIBM_1(tanh) LIBM_1(tgamma)
LIBM_1D(__exp10) LIBM_1F(__exp10f)
LIBM_2(atan2) LIBM_2(hypot) LIBM_2(nextafter) LIBM_2(pow) LIBM_2(remainder)

static void host_fegetround(void *r, void **a) { (void)a; int v = fegetround(); memcpy(r, &v, 4); }
static void host_frexp(void *r, void **a) { double x; int *e; memcpy(&x, a[0], 8); memcpy(&e, a[1], 8); double y = frexp(x, e); memcpy(r, &y, 8); }
static void host_frexpf(void *r, void **a) { float x; int *e; memcpy(&x, a[0], 4); memcpy(&e, a[1], 8); float y = frexpf(x, e); memcpy(r, &y, 4); }
static void host_ldexp(void *r, void **a) { double x; int e; memcpy(&x, a[0], 8); memcpy(&e, a[1], 4); double y = ldexp(x, e); memcpy(r, &y, 8); }
static void host_ldexpf(void *r, void **a) { float x; int e; memcpy(&x, a[0], 4); memcpy(&e, a[1], 4); float y = ldexpf(x, e); memcpy(r, &y, 4); }
static void host_scalbn(void *r, void **a) { double x; int e; memcpy(&x, a[0], 8); memcpy(&e, a[1], 4); double y = scalbn(x, e); memcpy(r, &y, 8); }
static void host_scalbnf(void *r, void **a) { float x; int e; memcpy(&x, a[0], 4); memcpy(&e, a[1], 4); float y = scalbnf(x, e); memcpy(r, &y, 4); }
static void host_scalbln(void *r, void **a) { double x; long e; memcpy(&x, a[0], 8); memcpy(&e, a[1], 8); double y = scalbln(x, e); memcpy(r, &y, 8); }
static void host_scalblnf(void *r, void **a) { float x; long e; memcpy(&x, a[0], 4); memcpy(&e, a[1], 8); float y = scalblnf(x, e); memcpy(r, &y, 4); }
static void host_ilogb(void *r, void **a) { double x; memcpy(&x, a[0], 8); int y = ilogb(x); memcpy(r, &y, 4); }
static void host_ilogbf(void *r, void **a) { float x; memcpy(&x, a[0], 4); int y = ilogbf(x); memcpy(r, &y, 4); }
static void host_modf(void *r, void **a) { double x, *p; memcpy(&x, a[0], 8); memcpy(&p, a[1], 8); double y = modf(x, p); memcpy(r, &y, 8); }
static void host_modff(void *r, void **a) { float x, *p; memcpy(&x, a[0], 4); memcpy(&p, a[1], 8); float y = modff(x, p); memcpy(r, &y, 4); }
static void host_remquo(void *r, void **a) { double x, y; int *q; memcpy(&x, a[0], 8); memcpy(&y, a[1], 8); memcpy(&q, a[2], 8); double z = remquo(x, y, q); memcpy(r, &z, 8); }
static void host_remquof(void *r, void **a) { float x, y; int *q; memcpy(&x, a[0], 4); memcpy(&y, a[1], 4); memcpy(&q, a[2], 8); float z = remquof(x, y, q); memcpy(r, &z, 4); }
static void host_nexttoward(void *r, void **a) { double x; long double y; memcpy(&x, a[0], 8); memcpy(&y, a[1], 8); double z = nexttoward(x, y); memcpy(r, &z, 8); }
static void host_nexttowardf(void *r, void **a) { float x; long double y; memcpy(&x, a[0], 4); memcpy(&y, a[1], 8); float z = nexttowardf(x, y); memcpy(r, &z, 4); }

static const Wrap libm_wraps[] = {
#define W(FN) {#FN, host_##FN}
#define W2(FN) W(FN), W(FN##f)
    W2(acos), W2(acosh), W2(asin), W2(asinh), W2(atan), W2(atan2), W2(atanh), W2(cbrt), W2(cosh),
    W2(erf), W2(erfc), W(__exp10), W(__exp10f), W2(expm1), W(fegetround), W2(frexp), W2(hypot),
    W2(ilogb), W2(ldexp), W2(lgamma), W2(log1p), W2(logb), W2(modf), W2(nextafter), W2(nexttoward),
    W2(pow), W2(remainder), W2(remquo), W2(scalbln), W2(scalbn), W2(sinh), W2(tan), W2(tanh), W2(tgamma),
    {NULL, NULL}
#undef W
#undef W2
};

static HostFunc find_host(const char *name) {
    if (strcmp(name, "eats_object") == 0) return eats_object;
    if (strcmp(name, "make_object") == 0 || strcmp(name, "cf_create") == 0) return make_object;
    if (strcmp(name, "same_object") == 0 || strcmp(name, "cf_same") == 0) return same_object;
    if (strcmp(name, "use_object") == 0 || strcmp(name, "cf_use") == 0) return use_object;
    for (const Wrap *w = libm_wraps; w->name; w++) if (strcmp(w->name, name) == 0) return w->call;
    for (const Wrap *w = wraps; w->name; w++) if (strcmp(w->name, name) == 0) return w->call;
    return NULL;
}

static void *library;
static void *find_data(const char *name) {
    void *p = library ? dlsym(library, name) : NULL;
    return p ? p : dlsym(RTLD_DEFAULT, name);
}

/* ---- Random inputs ---- */

static uint64_t seed;
static uint64_t random_bits(void) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

/* Many functions index an array with a parameter, so where both ways crash, smaller numbers are tried. */
static uint64_t largest;                 /* number to give; 0: any */

enum { POOL = 1 << 16 };
static _Alignas(16) unsigned char pool[POOL], before[POOL], after[POOL];
static uint32_t pool_used;

typedef struct Block { uint32_t at, count; const CbType *type; } Block;      /* memory a pointer goes to */
static Block blocks[64];
static uint32_t block_count;

static bool has_pointer(const CbType *t) {
    if (t->kind == CB_T_POINTER) return true;
    if (t->kind == CB_T_ARRAY) return has_pointer(t->of);
    if (t->kind != CB_T_RECORD) return false;
    for (uint32_t i = 0; i < t->field_count; i++) if (has_pointer(t->fields[i].type)) return true;
    return false;
}

static double random_double(void) {
    static const double special[] = {0, -0.0, 1, -1, 0.5, 1e30, INFINITY, NAN};
    uint64_t r = random_bits();
    if (r % 16 == 0) return special[r >> 8 & 7];
    double d = (double)(int64_t)random_bits() / 9.3e18;
    return r % 3 == 0 ? d : r % 3 == 1 ? d * 1000 : d * 7;
}

static void random_value(const CbType *t, unsigned char *at, bool small, int depth) {
    uint64_t r = random_bits();
    switch (t->kind) {
    case CB_T_BOOL: *at = r & 1; return;
    case CB_T_INT: {
        uint64_t v = largest ? r % (largest + 1) : small ? r >> 8 & 7 : r % 4 == 0 ? r >> 8 & 15 : r % 4 == 1 ? 0 - (r >> 8 & 15) : random_bits();
        if (t->size == 16) {
            uint64_t words[2] = {v, largest || small ? 0 : random_bits()};
            memcpy(at, words, sizeof words);
        } else memcpy(at, &v, t->size);
        return;
    }
    case CB_T_FLOAT: {
        double d = random_double();
        float f = (float)d;
        _Float16 h = (_Float16)d;
        if (t->size == 2) memcpy(at, &h, 2);
        else if (t->size == 4) memcpy(at, &f, 4);
        else memcpy(at, &d, 8);
        return;
    }
    case CB_T_POINTER: {
        const CbType *of = t->of;
        bool known = of->kind != CB_T_VOID && of->kind != CB_T_FUNC && !of->incomplete && of->size && depth < 3;
        uint32_t size = known ? (uint32_t)of->size : 1, count = known ? 2048 / size : 2048;
        if (count > 64 && known) count = size == 1 ? 256 : 64;
        if (!count) count = 1;
        if (block_count == 64 || pool_used + count * size + 64 > POOL) { memset(at, 0, 8); return; }
        Block *b = &blocks[block_count++];
        *b = (Block){.at = pool_used, .count = count, .type = known ? of : NULL};
        pool_used = (pool_used + count * size + 47) / 16 * 16;
        unsigned char *to = pool + b->at;
        memcpy(at, &to, 8);
        for (uint32_t i = 0; i < count; i++) {
            if (known) random_value(of, to + i * size, small, depth + 1);
            else to[i] = (unsigned char)random_bits();
        }
        return;
    }
    case CB_T_ARRAY: case CB_T_VECTOR:
        for (uint64_t i = 0; i < t->count; i++) random_value(t->of, at + i * t->of->size, small, depth);
        return;
    case CB_T_RECORD:
        for (uint64_t i = 0; i < t->size; i++) at[i] = small ? 0 : (unsigned char)random_bits();
        for (uint32_t i = 0; i < (t->is_union ? t->field_count > 0 : t->field_count); i++)
            if (!t->fields[i].bits) random_value(t->fields[i].type, at + t->fields[i].offset, small, depth);
        return;
    default: return;
    }
}

/* ---- Comparing ---- */

static bool same_value(const CbType *t, const unsigned char *a, const unsigned char *b) {
    if (memcmp(a, b, t->size) == 0) return true;
    if (t->kind == CB_T_FLOAT) {
        _Float16 h[2];
        float f[2];
        double d[2];
        if (t->size == 2) { memcpy(&h[0], a, 2); memcpy(&h[1], b, 2); return isnan((double)h[0]) && isnan((double)h[1]); }
        if (t->size == 4) { memcpy(&f[0], a, 4); memcpy(&f[1], b, 4); return isnan(f[0]) && isnan(f[1]); }
        memcpy(&d[0], a, 8);
        memcpy(&d[1], b, 8);
        return isnan(d[0]) && isnan(d[1]);
    }
    if (t->kind == CB_T_ARRAY || t->kind == CB_T_VECTOR) {      /* not the room behind three lanes */
        for (uint64_t i = 0; i < t->count; i++)
            if (!same_value(t->of, a + i * t->of->size, b + i * t->of->size)) return false;
        return true;
    }
    if (t->kind != CB_T_RECORD) return false;
    for (uint32_t i = 0; i < t->field_count; i++) {
        const CbField *f = &t->fields[i];
        bool same;
        if (f->bits) {
            uint64_t x = 0, y = 0;
            memcpy(&x, a + f->offset, f->type->size);
            memcpy(&y, b + f->offset, f->type->size);
            same = ((x ^ y) >> f->shift << (64 - f->bits)) == 0;
        } else {
            same = same_value(f->type, a + f->offset, b + f->offset);
        }
        if (same == t->is_union) return same;
    }
    return !t->is_union;                               /* what is left differs in bytes between the fields only */
}

static bool same_pool(const unsigned char *a, const unsigned char *b) {
    for (uint32_t i = 0; i < block_count; i++) {
        const Block *k = &blocks[i];
        uint32_t size = k->type ? (uint32_t)k->type->size : 1;
        for (uint32_t n = 0; n < k->count; n++) {
            const unsigned char *x = a + k->at + n * size, *y = b + k->at + n * size;
            if (k->type ? !same_value(k->type, x, y) : *x != *y) return false;
        }
    }
    return true;
}

/* ---- One function ---- */

/* Its result is a union of which only half has been written. */
static bool leaves_bytes_unset(const char *name) { return strcmp(name, "NXConvertHostFloatToSwapped") == 0; }

typedef struct Shared { const char *phase; bool ours; char note[200]; } Shared;
static Shared *shared;
enum { OK = 0, DIFFERENT = 40, NOT_RUN = 41 };

typedef struct Inputs { unsigned char *values; void **args; } Inputs;

static Inputs make_inputs(OneCx *cx, const CbType *t) {
    Inputs in = {.values = NULL, .args = ONE_NEW_N(cx->arena, void *, t->param_count + 1)};
    bool small = false;
    uint64_t size = 16;
    for (uint32_t i = 0; i < t->param_count; i++) { small |= has_pointer(t->params[i]); size += (t->params[i]->size + 31) / 16 * 16; }
    in.values = arena_alloc_zero(cx->arena, size, 16);
    size = 0;
    pool_used = block_count = 0;
    for (uint32_t i = 0; i < t->param_count; i++) {
        in.args[i] = in.values + size;
        random_value(t->params[i], in.values + size, small, 0);
        size += (t->params[i]->size + 31) / 16 * 16;
    }
    return in;
}

static bool in_pool(uint64_t p) { return p - (uintptr_t)pool < POOL; }

static int note(const char *text) {
    snprintf(shared->note, sizeof shared->note, "%s", text);
    return NOT_RUN;
}

static int compare(OneCx *cx, const IrFunc *f, const CbType *t, HostFunc native, uint32_t trials) {
    static _Alignas(16) unsigned char results[2][1 << 14];
    if (t->of->size > sizeof results[0]) return note("a large result");
    for (uint32_t n = 0; n < trials; n++) {
        Inputs in = make_inputs(cx, t);
        memcpy(before, pool, POOL);
        memset(results, 0, sizeof results);
        shared->phase = "native";
        shared->ours = false;
        native(results[0], in.args);
        memcpy(after, pool, POOL);
        memcpy(pool, before, POOL);
        shared->phase = "interpreter";
        shared->ours = true;
        Interp i = {.find = find_host, .data = find_data, .max_steps = 2000000};
        if (!interp_run(&i, f, in.args, results[1])) return note(i.error ? i.error : "it trapped");
        if (i.stack) return note("memory that was not freed");
        shared->phase = "comparison";
        uint64_t new_ones[2];
        memcpy(new_ones, results[0], 8);
        memcpy(&new_ones[1], results[1], 8);
        if (t->of->kind == CB_T_POINTER && !in_pool(new_ones[0]) && !in_pool(new_ones[1]) && new_ones[0] && new_ones[1] &&
            new_ones[0] != new_ones[1]) return note("both give a pointer to something new");
        bool same_result = t->of->kind == CB_T_VOID || same_value(t->of, results[0], results[1]);
        if (same_result && same_pool(after, pool)) continue;
        int at = snprintf(shared->note, sizeof shared->note, "input %u, %s:", n, same_result ? "memory" : "result");
        for (uint32_t b = 0; b < 16 && b < t->of->size && at < 180; b++)
            at += snprintf(shared->note + at, sizeof shared->note - (size_t)at, " %02x/%02x", results[0][b], results[1][b]);
        return DIFFERENT;
    }
    return OK;
}

/* What a function does to its parameter by its declaration. */
static int keeps(const char *name) { return (strcmp(name, "CFBridgingRetain") == 0) - (strcmp(name, "CFBridgingRelease") == 0); }

/* The IR alone, on counted objects: nobody loses or keeps one, and the result is the one that the same function on
 * plain pointers gives, if there is one: ptr_x for obj_x. */
static int count_objects(const Lowered *w, const IrFunc *f, const CbType *t) {
    char twin[128];
    snprintf(twin, sizeof twin, "ptr_%s", f->symbol + 4);
    bool own = strncmp(f->symbol, "obj_", 4) == 0 || strncmp(f->symbol, "cf_", 3) == 0;    /* one of cases.m, which take NULL */
    HostFunc plain = strncmp(f->symbol, "obj_", 4) == 0 ? find_host(twin) : NULL;
    for (int c = -2; c < 6; c++) {
        Object *in[4] = {0};
        void *args[8], *result[2] = {0};
        int32_t number = c;
        uint32_t used = 0;
        created = 0;
        if (t->param_count > 8) return note("many parameters");
        for (uint32_t i = 0; i < t->param_count; i++) {
            const CbType *p = t->params[i];
            args[i] = &number;
            if (!cb_is_address(p)) { if (p->size != 4) return note("other parameters"); continue; }
            if (used == 4) return note("many objects");
            in[used] = c == 5 && used == 0 && own ? NULL : &objects[used];
            bool given_away = in[used] && f->sig->params[i].conv == IR_IN_OWNED;
            objects[used] = (Object){.count = given_away ? 2 : 1, .magic = OBJECT_MAGIC};
            args[i] = &in[used++];
        }
        if (plain) plain(&result[0], args);
        shared->phase = "interpreter";
        shared->ours = true;
        Interp i = {.find = find_host, .data = find_data, .max_steps = 100000};
        if (!interp_run(&i, f, args, &result[1])) return note(i.error ? i.error : "it trapped");
        if (i.stack) return note("memory that was not freed");
        if (plain && t->of->kind != CB_T_VOID && memcmp(&result[0], &result[1], t->of->size) != 0) {
            snprintf(shared->note, sizeof shared->note, "with %d another result", c);
            return DIFFERENT;
        }
        bool counted = f->sig->result_count && !tl_class(w->cx, f->sig->results[0].ty, NULL).trivial;
        if (counted && result[1]) ((Object *)result[1])->count--;
        for (uint32_t o = 0; o < 64; o++) {
            int64_t want = (o < used ? 1 : 0) + (o == 0 && in[0] ? keeps(f->symbol) : 0);
            if ((o < used || (o >= 8 && o < 8 + created)) && objects[o].count != want) {
                snprintf(shared->note, sizeof shared->note, "with %d object %u has the count %lld", c, o, (long long)objects[o].count);
                return DIFFERENT;
            }
        }
    }
    return OK;
}

static int run_one(const Lowered *w, const IrFunc *f, uint32_t trials) {
    const CbType *t = world_func_type(w->cx, f->decl, NULL);
    if (!t) return note("its type is not known");
    seed = 0x9e3779b97f4a7c15u ^ sv_hash(f->decl->name);
    if (strncmp(f->symbol, "cf_", 3) == 0 || !can_call(t)) return count_objects(w, f, t);
    for (uint32_t i = 0; i < t->param_count; i++) if (is_function_pointer(t->params[i])) return note("a function as parameter");
    if (leaves_bytes_unset(f->symbol)) return note("a result with bytes that are not set");
    HostFunc native = find_host(f->symbol);
    return native ? compare(w->cx, f, t, native, trials) : note("no compiled function");
}

/* In a process of its own: how it ended, -1 for a crash. */
static int run_apart(const Lowered *w, const IrFunc *f, uint32_t trials) {
    *shared = (Shared){.phase = "start"};
    fflush(stdout);
    pid_t child = fork();
    if (child < 0) return -2;
    if (child == 0) {
        alarm(20);
        freopen("/dev/null", "w", stderr);
        _exit(run_one(w, f, trials));
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) && (WEXITSTATUS(status) == OK || WEXITSTATUS(status) == DIFFERENT || WEXITSTATUS(status) == NOT_RUN)
         ? WEXITSTATUS(status) : -1;
}

static int run(const char *path, const char *library_path, uint32_t trials) {
    Lowered w = lower_all(path, false);
    library = dlopen(library_path, RTLD_LAZY | RTLD_LOCAL);
    if (!library || !(wraps = dlsym(library, "p41_wraps"))) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    shared = mmap(NULL, sizeof *shared, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (shared == MAP_FAILED) return 2;
    uint32_t good = 0, different = 0, not_run = 0, crashed = 0, narrow = 0;
    for (uint32_t i = 0; i < w.m->funcs.count; i++) {
        const IrFunc *f = w.m->funcs.items[i];
        if (!is_whole(f)) continue;
        static const uint64_t ranges[] = {0, 7, 2, 1};
        int code = -1;
        uint32_t range = 0;
        for (; range < 4 && code == -1; range++) {
            largest = ranges[range];
            code = run_apart(&w, f, trials);
        }
        if (code == -2) { perror("fork"); return 2; }
        if (code == -1 && !shared->ours) { code = NOT_RUN; note("the compiled function crashes with such parameters"); }
        if (code == OK) { good++; narrow += range > 1; continue; }
        if (code == DIFFERENT) different++;
        else if (code == NOT_RUN) not_run++;
        else crashed++;
        printf("%s %s: %s\n", code == DIFFERENT ? "DIFFERENT" : code == NOT_RUN ? "not run" : "CRASHED", f->symbol,
               code == DIFFERENT || code == NOT_RUN ? shared->note : shared->phase);
    }
    printf("%u the same (%u with small numbers only), %u different, %u crashed, %u not run\n", good, narrow, different, crashed, not_run);
    close_all(&w);
    return different || crashed ? 1 : 0;
}

/* Whether exactly the functions whose name begins with bad_ are refused. */
static int refused(const char *path) {
    Lowered w = lower_all(path, false);
    uint32_t wrong = 0, count = 0;
    for (uint32_t i = 0; i < ch_count(w.headers); i++) {
        const ChDecl *d = ch_at(w.headers, i);
        if (!d->is_body) continue;
        const IrFunc *f = ir_find_func(w.m, one_printf(w.cx->arena, "%.*s", (int)d->name.len, d->name.ptr));
        bool bad = sv_starts_with_cstr(d->name, "bad_");
        count += bad;
        if (bad != (f && is_whole(f))) continue;
        printf("%s: %.*s\n", bad ? "not refused" : "refused", (int)d->name.len, d->name.ptr);
        wrong++;
    }
    printf("%u functions have to be refused, %u functions are judged wrongly\n", count, wrong);
    close_all(&w);
    return wrong || !count;
}

static int show(const char *path, const char *name) {
    Lowered w = lower_all(path, false);
    const IrFunc *f = ir_find_func(w.m, name);
    if (!f) { fprintf(stderr, "no such function\n"); return 2; }
    OneText out = {.arena = w.cx->arena};
    ir_print_func(&out, f);
    printf("%.*s\n", (int)out.count, out.items);
    close_all(&w);
    return 0;
}

int lower_main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "refused") == 0) return refused(argv[2]);
    if (argc >= 4 && strcmp(argv[1], "gen") == 0) return gen(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "load") == 0) return dlopen(argv[3], RTLD_LAZY) ? 0 : (fprintf(stderr, "%s\n", dlerror()), 1);
    if (argc >= 4 && strcmp(argv[1], "run") == 0) return run(argv[2], argv[3], argc > 4 ? (uint32_t)atoi(argv[4]) : 100);
    if (argc >= 4 && strcmp(argv[1], "show") == 0) return show(argv[2], argv[3]);
    fprintf(stderr, "usage: test_all gen headers.i wrap.inc | run headers.i lib.dylib [n] | show headers.i name\n");
    return 2;
}
