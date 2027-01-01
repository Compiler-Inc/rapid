/*
 * stress_test.c: what no header has: enormous functions, endless nesting, and text that is broken in every place.
 *
 *     test_all stress headers.i [rounds]     headers.i: what the broken texts are made from
 *
 * Whatever comes in, a function is either lowered to IR that the verifier accepts or refused with a reason, and the time
 * grows with the size of the text.
 */
#include "check.h"
#include "interp.h"
#include "programs.h"
#include "tl.h"
#include "world.h"

#include <stdlib.h>
#include <time.h>

typedef enum Fate { LOWERED, REFUSED, BROKEN } Fate;     /* BROKEN: no reason is given, or the verifier objects */

static Fate lower_one(OneCx *cx, IrModule *m, const Dcl *func, const char *symbol) {
    uint32_t mark = one_mark(cx);
    const TlFuncRef ref = {.decl = func, .entry = TL_ENTRY_SELF, .foreign = true};
    const CbBody *body = cb_parse(cx, func);
    if (!body) return one_clean_since(cx, mark) ? BROKEN : REFUSED;
    if (!one_clean_since(cx, mark)) return BROKEN;
    const IrSig *sig = tl_sig_of(cx, ref);
    if (!sig) return REFUSED;                          /* the test's own stand-in does not know a type */
    mark = one_mark(cx);
    IrFunc *f = ir_func(m, symbol, IR_SHARED, sig, func);
    if (!cb_lower(m, f, body)) return one_clean_since(cx, mark) || !f->refused ? BROKEN : REFUSED;
    return one_clean_since(cx, mark) && !f->refused && ir_verify_func(m, f) ? LOWERED : BROKEN;
}

/* ---- Enormous functions ---- */

typedef struct Out { char *text; size_t count, cap; } Out;

static void add(Out *o, const char *s) {
    size_t n = strlen(s);
    while (o->count + n + 1 > o->cap) {
        o->cap = o->cap ? o->cap * 2 : 4096;
        o->text = realloc(o->text, o->cap);
        if (!o->text) exit(2);
    }
    memcpy(o->text + o->count, s, n + 1);
    o->count += n;
}
/* `each` once for every number below n: `#` is that number, `@` the next one. */
static void repeat(Out *o, const char *each, uint32_t n) {
    char piece[256];
    for (uint32_t i = 0; i < n; i++) {
        size_t at = 0;
        for (const char *s = each; *s && at < sizeof piece - 16; s++) {
            if (*s == '#' || *s == '@') at += (size_t)snprintf(piece + at, 16, "%u", *s == '#' ? i : i + 1);
            else piece[at++] = *s;
        }
        piece[at] = 0;
        add(o, piece);
    }
}

/* In `middle` a `!` is the number of repetitions. */
typedef struct Shape {
    const char *name, *head, *each, *middle, *again, *tail;
    uint32_t fits, too_many;             /* numbers of repetitions; too_many 0: any number is fine */
} Shape;
#define F "static inline int f(int a) { "
static const Shape shapes[] = {
    {"sum", F "return a", " + a", "", "", "; }", 1900, 40000},
    {"conjunction", F "return a", " && a", "", "", "; }", 900, 40000},
    {"commas", F "return a", ", a", "", "", "; }", 1900, 40000},
    {"minus", F "return ", "- ", "a", "", "; }", 400, 40000},
    {"parentheses", F "return ", "(", "a", ")", "; }", 400, 40000},
    {"open parentheses", F "return ", "(", "", "", "", 0, 40000},
    {"blocks", F, "{", "", "}", " return a; }", 900, 40000},
    {"open blocks", F, "{", "", "", "", 0, 40000},
    {"else", F, "if (a == #) return #; else ", "return a; }", "", "", 900, 40000},
    {"loops", F, "while (a) ", "a--; return a; }", "", "", 900, 40000},
    {"choices", F "return ", "a == # ? # : ", "a; }", "", "", 400, 40000},
    {"labels", F "switch (a) { ", "case #: ", "return 1; } return 0; }", "", "", 10000, 0},
    {"assignments", F, "a = ", "3; return a; }", "", "", 900, 40000},
    {"links", "struct N { struct N *n; }; static inline struct N *f(struct N *a) { return a", "->n", "", "", "; }", 900, 40000},
    {"typedefs", "typedef int T0; ", "typedef T# T@; ", F "T! x = a; return x; }", "", "", 400, 40000},
    {"statements", F, "a = a * 3 + #; if (a == #) a++;", "return a; }", "", "", 25000, 0},
    {"variables", F, "int v# = a + #; ", "", "a += v#; ", "return a; }", 10000, 0},
    {"cases", F "switch (a) { ", "case #: a += 3; break; ", "} return a; }", "", "", 10000, 0},
    {"fields", "struct S { ", "int f#; ", "}; static inline int f(struct S *p) { int a = 0; ", "a += p->f#; ", "return a; }", 10000, 0},
    {"fields backwards", "struct S { ", "int f#; struct { int g#; };", "}; static inline int f(struct S *p) { return p->g0 + p->f0; }", "", "", 20000, 0},
    {"enumerators", "enum E { ", "E#, ", "}; static inline int f(int a) { ", "a += E#; ", "return a; }", 10000, 0},
    {"elements", "static inline int f(int a) { int v[] = { ", "a, ", "}; return v[3]; }", "", "", 40000, 0},
    {"named elements", F "struct { int v[50000]; } s = { ", ".v[#] = a, ", "}; return s.v[3]; }", "", "", 40000, 0},
    {"far element", F "int v[] = { [900000] = a }; return v[", "", "3]; }", "", "", 1, 0},
    {"string", F "return \"", "0123456789", "\"[a]; }", "", "", 40000, 0},
    {"long number", F "return ", "1", "; }", "", "", 0, 40000},
    {"stars", "static inline int f(int ", "*", "a) { return a == 0; }", "", "", 100000, 0},
    {"dimensions", F "int v", "[1]", "; v", "[0]", " = a; return a; }", 900, 40000},
    {"packed inside", "struct S { ", "struct { ", "int x; ", "} __attribute__((packed)) s#;", "}; static inline int f(struct S *a) { return sizeof *a; }", 400, 40000},
    {"types in types", F, "__typeof__(", "int", ")", " x = a; return x; }", 400, 40000},
    {"enums in types", F, "enum : ", "int x = a; return x; }", "", "", 0, 5000},
    {"functions in parameters", "static inline int f(int a", ", int b(int a", "", ")", ") { return a; }", 400, 40000},
    {"attributes", "static inline ", "__attribute__((unused)) ", "int f(int a) { return a; }", "", "", 50000, 0},
};
#undef F

static char reason[200];                 /* what became of the last one */

/* The seconds it took; *fate says what became of `f`. */
static double lower_shape(const Shape *s, uint32_t n, Fate *fate) {
    Out o = {0};
    add(&o, s->head);
    repeat(&o, s->each, n);
    for (const char *c = s->middle; *c; c++) {
        char number[16], one[2] = {*c, 0};
        snprintf(number, sizeof number, "%u", n);
        add(&o, *c == '!' ? number : one);
    }
    repeat(&o, s->again, n);
    add(&o, s->tail);
    ChHeaders *h = ch_open(o.text, o.count);
    OneCx *cx = one_test_cx("Test");
    world_open(cx, h);
    IrModule *m = ir_module_new(cx);
    /* The splitter of the test does not know broken text as a function; the reader gets it all the same. */
    ChDecl whole = {.text = sv_make(o.text, (uint32_t)o.count)};
    StrView name = sv_from_cstr("f");
    if (!ch_find(h, name, false)) imp_text(name, whole.text);
    clock_t start = clock();
    *fate = lower_one(cx, m, imp_func(name), "f");
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    snprintf(reason, sizeof reason, "%s", *fate == LOWERED ? "lowered" : cx->refusals.count ? cx->refusals.items[0].text : "no reason");
    imp_text(sv_empty(), sv_empty());
    one_test_cx_free(cx);
    ch_close(h);
    free(o.text);
    return seconds;
}

static void run_shapes(uint32_t part) {
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; i++) {
        const Shape *s = &shapes[i];
        Fate fate = LOWERED;
        double seconds = 0, few = 0;
        uint32_t many = s->fits < 5000 ? s->fits : s->fits / part;
        if (many) seconds = lower_shape(s, many, &fate);
        if (!CHECK(fate == LOWERED)) printf("  %s, %u times: %s\n", s->name, many, reason);
        if (s->too_many) {
            lower_shape(s, s->too_many, &fate);
            if (!CHECK(fate == REFUSED)) printf("  %s, %u times: %s\n", s->name, s->too_many, reason);
        }
        if (s->fits < 5000) continue;
        few = lower_shape(s, many / 8, &fate);
        printf("  %s: %u in %.1f ms, %u in %.1f ms\n", s->name, many / 8, few * 1e3, many, seconds * 1e3);
        /* 8 times as many; 40 times as long would be more than any noise */
        if (!CHECK(seconds < 0.02 || seconds < few * 40)) printf("  %s: the time grows faster than the text\n", s->name);
    }
}

/* ---- Broken text ---- */

static uint32_t state = 2463534242u;
static uint32_t draw(uint32_t below) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return below ? state % below : 0;
}

/* The start of each token, and the end of the text. */
static uint32_t boundaries(StrView s, uint32_t *at, uint32_t cap) {
    uint32_t n = 0;
    bool inside = false;
    for (uint32_t i = 0; i < s.len && n + 1 < cap; i++) {
        char c = s.ptr[i];
        bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!(word && inside) && c != ' ') at[n++] = i;
        inside = word;
    }
    at[n] = s.len;
    return n;
}

/* The text with one thing wrong: cut off, a token missing, twice, or another one in its place. */
static StrView break_text(StrView s, char *room, size_t size) {
    static const char *const others[] = {
        "(", ")", "{", "}", "[", "]", ";", ",", "*", "&", "-", "=", ".", "0", "1.5f", "-1", "sizeof", "int", "struct", "return",
        "case", "?", ":", "\"s\"", "'", "\"", "id", "void", "->", "++", "__attribute__((packed))", "unsigned", "a", "b", "#", "\\",
        "while", "else", "const", "typedef", "0x", "__builtin_trap()", "NULL", "break", "({", "})", "~", "%", "<<", "/", "!",
    };
    uint32_t at[2048], n = boundaries(s, at, 2048);
    if (!n) return s;
    uint32_t i = draw(n), from = at[i], to = at[i + 1];
    const char *put = "";
    int put_length = 0;
    switch (draw(4)) {
    case 0: to = s.len; break;
    case 1: break;
    case 2: put = s.ptr + from; put_length = (int)(to - from); to = from; break;
    default: put = others[draw(sizeof others / sizeof *others)]; put_length = (int)strlen(put);
    }
    int length = snprintf(room, size, "%.*s %.*s %.*s", (int)from, s.ptr, put_length, put, (int)(s.len - to), s.ptr + to);
    return length > 0 && (size_t)length < size ? sv_make(room, (uint32_t)length) : s;
}

static void run_broken(const char *path, uint32_t rounds) {
    size_t length;
    char *text = imp_read_file(path, &length);
    ChHeaders *h = ch_open(text, length);
    ONE_VEC(const ChDecl *) bodies = {0};
    Arena arena;
    arena_init(&arena, 0);
    for (uint32_t i = 0; i < ch_count(h); i++)
        if (ch_at(h, i)->is_body) *ONE_PUSH(&arena, &bodies) = ch_at(h, i);
    uint32_t fates[3] = {0};
    for (uint32_t r = 0; r < rounds && bodies.count; ) {
        OneCx *cx = one_test_cx("Test");
        world_open(cx, h);
        IrModule *m = ir_module_new(cx);
        for (uint32_t k = 0; k < 40 && r < rounds; k++, r++) {
            const ChDecl *d = bodies.items[draw(bodies.count)], *target = d;
            StrView name = d->name;
            if (draw(3) == 0) {                        /* a declaration that the function uses */
                uint32_t at[2048], n = boundaries(d->text, at, 2048), i = draw(n);
                uint32_t end = at[i];
                while (end < d->text.len && (d->text.ptr[end] == '_' || (d->text.ptr[end] | 32) >= 'a' ||
                                             (d->text.ptr[end] >= '0' && d->text.ptr[end] <= '9'))) end++;
                StrView used = sv_make(d->text.ptr + at[i], end - at[i]);
                const ChDecl *other = used.len ? ch_find(h, used, false) : NULL;
                if (other) { target = other; name = used; }
            }
            static char room[1 << 16];
            imp_text(name, break_text(target->text, room, sizeof room));
            arena_reset(cx->scratch);
            Fate fate = lower_one(cx, m, imp_func(d->name), one_printf(cx->arena, "f%u", r));
            fates[fate]++;
            if (fate == BROKEN && fates[BROKEN] <= 10)
                printf("  %s by round %u in %.*s: %.*s\n", cx->refusals.count ? cx->refusals.items[cx->refusals.count - 1].text : "",
                       r, (int)d->name.len, d->name.ptr, (int)strnlen(room, 600), room);
        }
        imp_text(sv_empty(), sv_empty());
        one_test_cx_free(cx);
    }
    CHECK(fates[BROKEN] == 0 && fates[REFUSED] > rounds / 4);
    printf("broken texts: %u refused, %u lowered, %u without a reason or with bad IR\n", fates[REFUSED], fates[LOWERED], fates[BROKEN]);
    arena_free(&arena);
    ch_close(h);
    free(text);
}

int stress_main(const char *path, uint32_t rounds) {
    run_shapes(rounds < 1000 ? 8 : 1);
    run_broken(path, rounds);
    return check_done("enormous and broken C functions");
}
