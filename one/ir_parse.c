/*
 * ir_parse.c: reads the text that ir_print.c writes, and what people write by hand in the same form.
 *
 * Two walks over the text. The first enters every function, global and key path, so that they can be used before they
 * are written. The second reads the bodies. In a body the blocks are read in an order in which each comes after those
 * that dominate it: an operand is known then before it is used, and the builder can compute the type of each result.
 *
 * Beyond what the printer writes, `//` comments, empty lines, any names for values, `: $type` behind an operand (it is
 * compared) and SIL's `[static]` accesses are understood. The signature behind `function_ref @f` declares f if nothing
 * else in the text does.
 */
#include "ir_priv.h"
#include "lexer.h"
#include "one_abi.h"

#include "parser.h"

typedef enum Kind { KIND_TYPE = 1, KIND_SIG, KIND_SUBSTS, KIND_CONF, KIND_REF, KIND_VARIABLE } Kind;

/* The same types and declarations come again and again, so what a piece of text means is remembered. */
typedef struct Meaning {
    Kind kind;                         /* 0: free */
    const void *in, *extra;            /* what the meaning depends on besides the text */
    StrView text;
    uint64_t hash;
    const void *meaning;
    uint32_t used;                     /* bytes of the text that belong to it */
} Meaning;

typedef struct Name { StrView text; uint32_t number, round; } Name;        /* number + 1; 0 or an old round: free */

/* Names in one function to small numbers. `%12` and `bb3` go straight through a list. */
typedef struct Names {
    ONE_VEC(uint32_t) by_digits;       /* number + 1 */
    Name *slots;
    uint32_t count, cap;
    uint32_t round;                    /* one for each function, so that a large table need not be cleared */
} Names;

typedef struct Text {                  /* a block before it is read */
    const char *params, *body, *last;  /* behind its name; first and last instruction */
    uint32_t preds;
    bool seen;
    IrBlock *block;
} Text;

typedef struct Rd {
    OneCx *cx;
    IrModule *m;
    IrStage stage;                     /* of `sil_stage` */
    Arena *arena;                      /* cx->arena: the reader keeps its tables there */
    const char *p;
    const char *why, *why_at;          /* the first mistake */
    const GenSig *in;
    Meaning *meanings;
    uint32_t meaning_count, meaning_cap;

    /* the function being read */
    IrFunc *f;
    Names value_names, block_names;
    ONE_VEC(IrValue *) values;
    ONE_VEC(Text) texts;

    /* the instruction being read */
    ONE_VEC(IrValue *) operands;
    ONE_VEC(IrCase) cases;
    ONE_VEC(IrSucc) succs;
    ONE_VEC(const Conf *) confs;
    ONE_VEC(const Ty *) types;
    ONE_VEC(StrView) results;
} Rd;

/* ---- Characters ---- */

static bool fail_at(Rd *r, const char *at, const char *why) {
    if (!r->why) { r->why = why; r->why_at = at; }
    return false;
}
static bool fail(Rd *r, const char *why) { return fail_at(r, r->p, why); }

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_lower(char c) { return (c >= 'a' && c <= 'z') || c == '_'; }
static bool is_ident(char c) {
    return is_lower(c) || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '$' || (unsigned char)c >= 0x80;
}

static void skip_blanks(Rd *r) {
    while (*r->p == ' ' || *r->p == '\t' || *r->p == '\r') r->p++;
    if (r->p[0] == '/' && r->p[1] == '/') r->p += strcspn(r->p, "\n");
}
static void skip_lines(Rd *r) {
    for (skip_blanks(r); *r->p == '\n'; skip_blanks(r)) r->p++;
}
static const char *end_of_line(const char *p) {
    const char *end = strchr(p, '\n');
    return end ? end : p + strlen(p);
}
static bool at_end_of_line(Rd *r) {
    skip_blanks(r);
    return *r->p == '\n' || *r->p == 0;
}

/* Moves past `text` if it comes next. A blank in it stands for any number of blanks. */
static bool take(Rd *r, const char *text) {
    const char *start = r->p;
    skip_blanks(r);
    for (const char *t = text; *t; t++) {
        if (*t == ' ') { skip_blanks(r); continue; }
        if (*r->p != *t) { r->p = start; return false; }
        r->p++;
    }
    char last = r->p[-1];
    if (last != '$' && is_ident(last) && is_ident(*r->p)) { r->p = start; return false; }
    return true;
}
static bool expect(Rd *r, const char *text) {
    return take(r, text) || fail(r, one_printf(r->arena, "`%s` is missing here", text));
}

static StrView word(Rd *r) {
    skip_blanks(r);
    const char *start = r->p;
    while (is_ident(*r->p) || *r->p == '.') r->p++;
    return sv_make(start, (uint32_t)(r->p - start));
}

static bool number(Rd *r, uint64_t *out) {
    skip_blanks(r);
    if (!is_digit(*r->p)) return fail(r, "a number is missing here");
    uint64_t n = 0;
    for (; is_digit(*r->p); r->p++) {
        uint64_t digit = (uint64_t)(*r->p - '0');
        if (n > (UINT64_MAX - digit) / 10) return fail(r, "the number is too large");
        n = n * 10 + digit;
    }
    *out = n;
    return true;
}
static bool number32(Rd *r, uint32_t *out) {
    uint64_t n = 0;
    if (!number(r, &n)) return false;
    if (n > UINT32_MAX) return fail(r, "the number is too large");
    *out = (uint32_t)n;
    return true;
}

static int hex_digit(char c) {
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static bool hex_number(Rd *r, uint64_t *out) {
    skip_blanks(r);
    if (r->p[0] != '0' || r->p[1] != 'x') return fail(r, "`0x` is missing here");
    r->p += 2;
    uint64_t n = 0;
    const char *start = r->p;
    for (; hex_digit(*r->p) >= 0; r->p++) {
        if (n >> 60) return fail(r, "the number is too large");
        n = n << 4 | (uint64_t)hex_digit(*r->p);
    }
    *out = n;
    return r->p > start || fail(r, "hexadecimal digits are missing here");
}

/* "...", with what `quoted` in ir_print.c writes for special bytes. */
static bool string(Rd *r, StrView *out) {
    if (!expect(r, "\"")) return false;
    const char *start = r->p;
    uint32_t len = 0;
    for (const char *q = start; *q != '"'; q++, len++) {
        if (*q == 0 || *q == '\n') return fail(r, "the end of the string is missing");
        if (*q == '\\' && *++q == 0) return fail(r, "the end of the string is missing");
    }
    char *to = one_alloc(r->arena, (size_t)len + 1);
    uint32_t n = 0;
    while (*r->p != '"') {
        char c = *r->p++;
        if (c == '\\') {
            c = *r->p++;
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
            else if (c == '0') c = 0;
            else if (c == 'x') {
                int high = hex_digit(r->p[0]), low = high < 0 ? -1 : hex_digit(r->p[1]);
                if (low < 0) return fail(r, "two hexadecimal digits are needed");
                c = (char)(high << 4 | low);
                r->p += 2;
            } else if (c != '"' && c != '\\' && c != '\'') return fail(r, "unknown escape in a string");
        }
        to[n++] = c;
    }
    r->p++;
    *out = sv_make(to, n);
    return true;
}

/* `@name` or `@"any name"`, NUL-terminated. */
static bool symbol(Rd *r, const char **out) {
    if (!expect(r, "@")) return false;
    if (*r->p == '"') {
        StrView s;
        if (!string(r, &s)) return false;
        *out = s.ptr;
        return !memchr(s.ptr, 0, s.len) || fail(r, "a symbol cannot have a zero byte");
    }
    const char *start = r->p;
    while (is_ident(*r->p) || *r->p == '.') r->p++;
    if (r->p == start) return fail(r, "a symbol is missing here");
    *out = arena_copy_bytes(r->arena, start, (size_t)(r->p - start));
    return *out || fail(r, "out of memory");
}

/* ---- Names of values and blocks ---- */

static bool plain_number(StrView s, uint32_t *n) {
    if (s.len == 0 || s.len > 9 || (s.len > 1 && s.ptr[0] == '0')) return false;
    *n = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        if (!is_digit(s.ptr[i])) return false;
        *n = *n * 10 + (uint32_t)(s.ptr[i] - '0');
    }
    return true;
}

static bool is_used(const Names *n, const Name *slot) { return slot->number && slot->round == n->round; }

static Name *name_slot(const Names *n, StrView s) {
    uint32_t at = (uint32_t)ir_hash_bytes(s.ptr, s.len) & (n->cap - 1);
    while (is_used(n, &n->slots[at]) && !sv_eq(n->slots[at].text, s)) at = (at + 1) & (n->cap - 1);
    return &n->slots[at];
}

/* The place for number + 1, 0 if the name is new. Numbers far beyond the count so far are kept like other names, and
 * stay there when the list has grown to them. */
static uint32_t *name_number(Arena *arena, Names *n, StrView s) {
    uint32_t digits;
    if (plain_number(s, &digits) && digits < (uint64_t)n->by_digits.count * 2 + 1024) {
        while (n->by_digits.count <= digits) *ONE_PUSH(arena, &n->by_digits) = 0;
        uint32_t *place = &n->by_digits.items[digits];
        if (*place || !n->count) return place;
        Name *early = name_slot(n, s);
        return is_used(n, early) ? &early->number : place;
    }
    if (n->count * 2 >= n->cap) {
        Names old = *n;
        n->cap = old.cap ? old.cap * 2 : 64;
        n->slots = ONE_NEW_N(arena, Name, n->cap);
        for (uint32_t i = 0; i < old.cap; i++) {
            if (is_used(&old, &old.slots[i])) *name_slot(n, old.slots[i].text) = old.slots[i];
        }
    }
    Name *slot = name_slot(n, s);
    if (!is_used(n, slot)) { *slot = (Name){.text = s, .round = n->round}; n->count++; }
    return &slot->number;
}

/* For the next function. The lists keep their memory. */
static void forget_names(Names *n) {
    n->by_digits.count = 0;
    n->count = 0;
    n->round++;
}

/* ---- Meanings of text ---- */

static Meaning *meaning_slot(const Rd *r, const Meaning *key) {
    uint32_t at = (uint32_t)key->hash & (r->meaning_cap - 1);
    for (;; at = (at + 1) & (r->meaning_cap - 1)) {
        Meaning *m = &r->meanings[at];
        if (!m->kind) return m;
        if (m->hash == key->hash && m->kind == key->kind && m->in == key->in && m->extra == key->extra &&
            sv_eq(m->text, key->text)) {
            return m;
        }
    }
}

static Meaning *find_meaning(Rd *r, Kind kind, const void *extra, StrView text) {
    if (r->meaning_count * 2 >= r->meaning_cap) {
        Meaning *old = r->meanings;
        uint32_t old_cap = r->meaning_cap;
        r->meaning_cap = old_cap ? old_cap * 2 : 256;
        r->meanings = ONE_NEW_N(r->arena, Meaning, r->meaning_cap);
        for (uint32_t i = 0; i < old_cap; i++) if (old[i].kind) *meaning_slot(r, &old[i]) = old[i];
    }
    Meaning key = {.kind = kind, .in = kind == KIND_REF ? NULL : r->in, .extra = extra, .text = text};
    uint64_t h = ir_hash_mix(ir_hash_bytes(text.ptr, text.len), (uint64_t)kind);
    key.hash = ir_hash_mix(ir_hash_mix(h, (uint64_t)(uintptr_t)key.in), (uint64_t)(uintptr_t)extra);
    Meaning *m = meaning_slot(r, &key);
    if (!m->kind) { *m = key; r->meaning_count++; }
    return m;
}

/* A guess where the text of a type ends, only as a key for the table: whoever reads it says where it really ends, and
 * a meaning that reaches beyond the guess is not kept. */
static StrView guess_end(const char *p) {
    const char *start = p;
    uint32_t depth = 0;
    for (; *p && *p != '\n'; p++) {
        if (*p == '(' || *p == '<' || *p == '[' || *p == '{') depth++;
        else if (*p == ')' || *p == ']' || *p == '}' || (*p == '>' && p > start && p[-1] != '-')) {
            if (!depth) break;
            depth--;
        } else if (!depth) {
            if (*p == ',') break;
            if (*p == ' ' && (strchr(":{*/", p[1]) || strncmp(p, " to ", 4) == 0 || strncmp(p, " in ", 4) == 0 ||
                              strncmp(p, " as ", 4) == 0)) {
                break;
            }
        }
    }
    return sv_make(start, (uint32_t)(p - start));
}

static const void *read_meaning(Rd *r, Kind kind, const void *extra) {
    const char **text = &r->p, *why = NULL;
    switch (kind) {
    case KIND_TYPE: {
        const Ty *t = ty_parse(r->cx, text, r->in, &why);
        if (t && !ty_known(t)) { fail(r, "the type is not known"); return NULL; }
        if (!t) fail(r, why ? why : "this is not a type");
        return t;
    }
    case KIND_SIG: {
        const IrSig *s = ir_parse_sig_in(r->cx, text, r->in, &why);
        if (!s) fail(r, why ? why : "this is not a lowered signature");
        return s;
    }
    case KIND_SUBSTS: {
        const Substs *s = ty_parse_substs(r->cx, text, extra, r->in, &why);
        if (!s) fail(r, why ? why : "these are not substitutions");
        return s;
    }
    case KIND_CONF: {
        const Conf *c = ty_parse_conf(r->cx, text, r->in, &why);
        if (!c) fail(r, why ? why : "this is not a conformance");
        return c;
    }
    default: return NULL;
    }
}

/* The type reader may have looked for more on the next lines. */
static const void *read_trimmed(Rd *r, Kind kind, const void *extra) {
    const char *start = r->p;
    const void *made = read_meaning(r, kind, extra);
    while (made && r->p > start && strchr(" \t\r\n", r->p[-1])) r->p--;
    return made;
}

static const void *meaning(Rd *r, Kind kind, const void *extra) {
    skip_blanks(r);
    const char *start = r->p;
    if (!r->m) return read_trimmed(r, kind, extra);         /* one signature: nothing comes again */
    StrView guess = guess_end(start);
    if (kind == KIND_SUBSTS && *start == '<') {              /* `<...>` ends by itself; a list of operands follows */
        const char *q = start + 1;
        for (uint32_t depth = 1; depth && *q && *q != '\n'; q++) {
            if (*q == '<') depth++;
            else if (*q == '>' && q[-1] != '-') depth--;
        }
        guess = sv_make(start, (uint32_t)(q - start));
    }
    const Meaning *known = find_meaning(r, kind, extra, guess);
    if (known->meaning) { r->p += known->used; return known->meaning; }
    const void *made = read_trimmed(r, kind, extra);
    if (made && (size_t)(r->p - start) <= guess.len) {
        /* Reading may have entered others, so the place is looked up again. */
        Meaning *m = find_meaning(r, kind, extra, guess);
        m->meaning = made;
        m->used = (uint32_t)(r->p - start);
    }
    return made;
}

static bool type(Rd *r, const Ty **out) { return expect(r, "$") && (*out = meaning(r, KIND_TYPE, NULL)) != NULL; }
static bool signature(Rd *r, const IrSig **out) {
    return expect(r, "$") && (*out = meaning(r, KIND_SIG, NULL)) != NULL;
}

/* ---- Signatures ---- */

typedef struct ConvName { const char *name; IrConv conv; } ConvName;
static const ConvName param_convs[] = {
    {"@owned", IR_IN_OWNED}, {"@guaranteed", IR_IN_GUARANTEED}, {"@in", IR_INDIRECT_IN},
    {"@in_guaranteed", IR_INDIRECT_IN_GUARANTEED}, {"@inout", IR_INDIRECT_INOUT},
    {"@inout_aliasable", IR_INDIRECT_ALIASABLE}, {"@pack_guaranteed", IR_PACK_GUARANTEED},
    {"@pack_owned", IR_PACK_OWNED}, {"@pack_inout", IR_PACK_INOUT}, {NULL, IR_IN_TRIVIAL},
};
static const ConvName result_convs[] = {
    {"@owned", IR_OUT_OWNED}, {"@unowned", IR_OUT_UNOWNED}, {"@autoreleased", IR_OUT_AUTORELEASED},
    {"@unowned_inner_pointer", IR_OUT_INNER_POINTER}, {"@guaranteed", IR_OUT_GUARANTEED},
    {"@guaranteed_address", IR_OUT_GUARANTEED_ADDRESS}, {"@inout", IR_OUT_INOUT},
    {"@out", IR_INDIRECT_OUT}, {"@pack_out", IR_PACK_OUT},
    {NULL, IR_OUT_TRIVIAL},
};
typedef struct RepName { const char *name; IrRep rep; } RepName;
static const RepName reps[] = {
    {"@callee_guaranteed", IR_REP_THICK}, {"@convention(thin)", IR_REP_THIN}, {"@convention(method)", IR_REP_METHOD},
    {"@convention(witness_method", IR_REP_WITNESS}, {"@convention(closure)", IR_REP_CLOSURE},
    {"@convention(objc_method)", IR_REP_OBJC_METHOD}, {"@convention(c)", IR_REP_C},
    {"@convention(block)", IR_REP_BLOCK},
    {"@convention(keypath_accessor_getter)", IR_REP_KEYPATH_GETTER},
    {"@convention(keypath_accessor_setter)", IR_REP_KEYPATH_SETTER},
    {"@convention(keypath_accessor_equals)", IR_REP_KEYPATH_EQUALS},
    {"@convention(keypath_accessor_hash)", IR_REP_KEYPATH_HASH}, {NULL, IR_REP_THICK},
};


typedef ONE_VEC(IrSlotTy) Slots;
typedef struct SigText {
    IrSig sig;
    IrSlotTy error;
    Slots params, results, yields;
    ONE_VEC(AbiForeignSlot) c_params;      /* as many as params */
    AbiForeign foreign;
    bool is_foreign;                       /* any word of C was there */
} SigText;

/* 0:4:4:0:float:s */
static bool c_piece(Rd *r, AbiPiece *p) {
    static const char *const classes[] = {"word", "pair", "float", "vector"};
    uint32_t n[4] = {0};
    for (uint32_t i = 0; i < 4; i++) if (!number32(r, &n[i]) || !expect(r, ":")) return false;
    if (n[1] > 255 || n[2] > 255 || n[3] > 255) return fail(r, "the number is too large");
    uint32_t c = 0;
    while (c < 4 && !take(r, classes[c])) c++;
    if (c == 4) return fail(r, "`word`, `pair`, `float` or `vector` is missing here");
    *p = (AbiPiece){.offset = n[0], .size = (uint8_t)n[1], .width = (uint8_t)n[2], .bits = (uint8_t)n[3],
                    .cls = (AbiClass)c, .sign_extend = take(r, ":s"), .zero_extend = take(r, ":z")};
    return true;
}

/* A word for what C adds to a slot; true without one. *found says whether it was there. */
static bool c_slot(Rd *r, AbiForeignSlot *s, bool *found) {
    static const char *const kinds[] = {"@c_auto", "@c_signed", "@c_unsigned", "@c_record", "@c_homogeneous"};
    uint32_t k = 0;
    while (k < 5 && !take(r, kinds[k])) k++;
    *found = k < 5;
    if (!*found) return true;
    s->kind = (AbiForeignKind)k;
    if (*r->p != '(') return true;
    r->p++;
    ONE_VEC(AbiPiece) members = {0};
    do if (!c_piece(r, ONE_PUSH(r->arena, &members))) return false; while (take(r, ","));
    s->members = members.items;
    s->member_count = members.count;
    return expect(r, ")");
}

/* The words in front of the type, in any order. `t` NULL: no words of C, no implicit parameter. */
static bool slot(Rd *r, const ConvName *convs, IrSlotTy *s, SigText *t, AbiForeignSlot *c) {
    const ConvName *conv = NULL, *none = convs;
    while (none->name) none++;
    for (;;) {
        bool is_c = false;
        const ConvName *next = convs;
        if (t && !c_slot(r, c, &is_c)) return false;
        if (is_c) { t->is_foreign = true; continue; }
        if (take(r, "@sil_sending")) { s->sending = true; continue; }
        if (take(r, "@sil_isolated")) { s->isolated = true; continue; }
        if (t && t->params.count == 1 && take(r, "@sil_implicit_leading_param")) { t->sig.caller_iso = true; continue; }
        while (!conv && next->name && !take(r, next->name)) next++;
        if (conv || !next->name) break;
        conv = next;
    }
    s->conv = conv ? conv->conv : none->conv;
    s->ty = meaning(r, KIND_TYPE, NULL);
    return s->ty != NULL;
}

/* @convention(witness_method: M.P) */
static bool witness_protocol(Rd *r, IrSig *s) {
    if (take(r, ")")) return true;
    if (!expect(r, ":")) return false;
    StrView name = word(r);
    const char *dot = memchr(name.ptr, '.', name.len);
    if (!dot) return fail_at(r, name.ptr, "the name of a protocol is missing here");
    const char *module = one_printf(r->cx->scratch, "%.*s", (int)(dot - name.ptr), name.ptr);
    const char *path = one_printf(r->cx->scratch, "%.*s", (int)(name.ptr + name.len - dot - 1), dot + 1);
    s->witness_proto = dcl_find_type(r->cx, module, path);
    if (!s->witness_proto || s->witness_proto->kind != DCL_PROTOCOL) {
        return fail_at(r, name.ptr, "no protocol has this name");
    }
    return expect(r, ")");
}

static bool fixed_arguments(Rd *r, SigText *t, bool variadic) {
    t->is_foreign = true;
    t->foreign.variadic = variadic;
    return number32(r, &t->foreign.fixed_args) && expect(r, ")");
}

static bool sig_attributes(Rd *r, SigText *t) {
    IrSig *s = &t->sig;
    bool has_rep = false;
    for (;;) {
        skip_blanks(r);
        if (take(r, "@pseudogeneric")) s->pseudogeneric = true;
        else if (take(r, "@caller_isolated")) s->caller_iso = true;
        else if (take(r, "@isolated(any)")) s->erased_iso = true;
        else if (take(r, "@noescape")) s->noescape = true;
        else if (take(r, "@Sendable")) s->sendable = true;
        else if (take(r, "@async")) s->async = true;
        else if (take(r, "@yield_once_2")) s->coro = IR_CORO_YIELD_ONCE_2;
        else if (take(r, "@yield_once")) s->coro = IR_CORO_YIELD_ONCE;
        else if (take(r, "@c_variadic(")) { if (!fixed_arguments(r, t, true)) return false; }
        else if (take(r, "@c_fixed(")) { if (!fixed_arguments(r, t, false)) return false; }
        else {
            const RepName *rep = reps;
            while (rep->name && !take(r, rep->name)) rep++;
            if (!rep->name) return has_rep || fail(r, "`@convention(...)` or `@callee_guaranteed` is missing here");
            if (has_rep) return fail(r, "a second calling convention");
            s->rep = rep->rep;
            has_rep = true;
            if (s->rep == IR_REP_WITNESS && !witness_protocol(r, s)) return false;
        }
    }
}

/* `@error T` as SIL writes it: whether the callee gives away something that must be destroyed depends on the type. */
static IrConv error_conv(Rd *r, const Ty *ty) {
    TlClass c = tl_class(r->cx, ty, r->in);
    return c.known && c.trivial ? IR_OUT_TRIVIAL : IR_OUT_OWNED;
}

static bool sig_error(Rd *r, SigText *t, bool indirect) {
    if (t->sig.error) return fail(r, "a second error");
    t->sig.error = &t->error;
    bool trivial = !indirect && take(r, "@trivial");
    if (!slot(r, result_convs, &t->error, NULL, NULL)) return false;
    if (indirect) t->error.conv = IR_INDIRECT_OUT;
    else if (t->error.conv == IR_OUT_TRIVIAL && !trivial) t->error.conv = error_conv(r, t->error.ty);
    return true;
}

static bool sig_result(Rd *r, SigText *t) {
    if (take(r, "@yields")) return slot(r, param_convs, ONE_PUSH(r->arena, &t->yields), NULL, NULL);
    if (take(r, "@error_indirect")) return sig_error(r, t, true);
    if (take(r, "@error")) return sig_error(r, t, false);
    return slot(r, result_convs, ONE_PUSH(r->arena, &t->results), NULL, NULL);
}

/* The stock compiler writes nothing in front of an object that C or Objective-C borrows. */
static IrConv bare_param_conv(Rd *r, const SigText *t, const Ty *ty) {
    if (t->sig.rep != IR_REP_C && t->sig.rep != IR_REP_OBJC_METHOD && t->sig.rep != IR_REP_BLOCK) return IR_IN_TRIVIAL;
    TlClass c = tl_class(r->cx, ty, r->in);
    return c.known && !c.trivial ? IR_IN_GUARANTEED : IR_IN_TRIVIAL;
}

static bool sig_params(Rd *r, SigText *t) {
    if (!expect(r, "(")) return false;
    if (take(r, ")")) return true;
    do {
        IrSlotTy *s = ONE_PUSH(r->arena, &t->params);
        if (!slot(r, param_convs, s, t, ONE_PUSH(r->arena, &t->c_params))) return false;
        if (s->conv == IR_IN_TRIVIAL) s->conv = bare_param_conv(r, t, s->ty);
    } while (take(r, ","));
    return expect(r, ")");
}

static bool sig_results(Rd *r, SigText *t) {
    bool is_c = false;
    if (!expect(r, "->") || !c_slot(r, &t->foreign.result, &is_c)) return false;
    if (is_c) t->is_foreign = true;
    if (!take(r, "(")) return sig_result(r, t);
    if (take(r, ")")) return true;
    do if (!sig_result(r, t)) return false; while (take(r, ","));
    return expect(r, ")");
}

static const IrSig *sig_text(Rd *r) {
    SigText t = {0};
    IrSig *s = &t.sig;
    const GenSig *outer = r->in;
    if (!sig_attributes(r, &t)) return NULL;
    skip_blanks(r);
    if (*r->p == '<') {
        const char *why = NULL;
        s->generics = ty_parse_sig(r->cx, &r->p, &why);
        if (!s->generics) { fail(r, why ? why : "this is not a generic signature"); return NULL; }
        r->in = s->generics;
    }
    bool ok = sig_params(r, &t) && sig_results(r, &t);
    r->in = outer;
    if (!ok) return NULL;
    s->params = t.params.items;   s->param_count = t.params.count;
    s->results = t.results.items; s->result_count = t.results.count;
    s->yields = t.yields.items;   s->yield_count = t.yields.count;
    t.foreign.params = t.c_params.items;
    if (t.is_foreign) s->foreign = &t.foreign;
    return ir_sig(r->cx, s);
}

const IrSig *ir_parse_sig_in(OneCx *cx, const char **text, const GenSig *in, const char **why) {
    Rd r = {.cx = cx, .arena = cx->arena, .p = *text, .in = in};
    const IrSig *s = sig_text(&r);
    if (s) *text = r.p;
    else *why = r.why;
    return s;
}

const IrSig *ir_parse_sig(OneCx *cx, const char **text, const char **why) {
    return ir_parse_sig_in(cx, text, NULL, why);
}

/* ---- Declarations ---- */

static bool ref_path(Rd *r, IrRef *ref) {                   /* M.Box.n, M.Box."+" */
    const char *start = r->p, *dot = NULL;
    for (;;) {
        const char *name = r->p;
        while (ir_is_name_char(*r->p)) r->p++;
        if (r->p == name) break;
        ref->base = sv_make(name, (uint32_t)(r->p - name));
        if (*r->p != '.') break;
        dot = r->p++;
    }
    if (dot && dot + 1 == r->p && *r->p == '"') {
        const char *end = strpbrk(++r->p, "\"\n");
        if (!end || *end != '"') return fail(r, "the end of the string is missing");
        ref->base = sv_make(r->p, (uint32_t)(end - r->p));
        r->p = end + 1;
    } else if (!dot || dot + 1 == r->p) {
        return fail_at(r, start, "the full name of a declaration is missing here");
    }
    ref->name = sv_make(start, (uint32_t)(dot - start));
    return true;
}

/* The type of a method ends in front of `, $` or ` : $`. */
static StrView method_type(Rd *r) {
    skip_blanks(r);
    const char *start = r->p;
    for (uint32_t depth = 0; *r->p && *r->p != '\n'; r->p++) {
        char c = *r->p;
        if (c == '(' || c == '<' || c == '[' || c == '{') depth++;
        else if (depth && (c == ')' || c == ']' || c == '}' || (c == '>' && r->p[-1] != '-'))) depth--;
        else if (!depth && (c == ',' || (c == ' ' && r->p[1] == ':'))) break;
    }
    return sv_make(start, (uint32_t)(r->p - start));
}

static bool ref_text(Rd *r, IrOp op, IrRef *ref) {          /* behind the `#` */
    if (*r->p == '"') {
        ref->full = true;
        if (!string(r, &ref->name)) return false;
        if (*r->p == '#') { r->p++; if (!string(r, &ref->type)) return false; }
    } else if (!ref_path(r, ref)) {
        return false;
    }
    if (*r->p == '!') { r->p++; ref->suffix = word(r); }
    const char *end = r->p;
    if (!ir_names_method(op) || !take(r, ":")) return true;
    skip_blanks(r);
    if (*r->p == '$') { r->p = end; return true; }          /* that is the signature */
    StrView type = method_type(r);
    if (!ref->full) ref->type = type;
    return true;
}

/* `op`: the instruction it stands in. *allocating, if asked for: whether it is the allocating form of an init. */
static bool reference_in(Rd *r, IrOp op, const Dcl **out, bool *allocating) {
    if (!expect(r, "#")) return false;
    const char *start = r->p;
    IrRef ref = {.requirement = op == IR_WITNESS_METHOD_OP};
    if (!ref_text(r, op, &ref)) return false;
    if (allocating) *allocating = ref.suffix.len >= 9 && memcmp(ref.suffix.ptr, "allocator", 9) == 0;
    Meaning *m = find_meaning(r, KIND_REF, ref.requirement ? r : NULL, sv_make(start, (uint32_t)(r->p - start)));
    if (!m->meaning) m->meaning = ir_find_ref(r->cx, &ref);
    *out = m->meaning;
    return *out || fail_at(r, start, "no such declaration, or more than one");
}
static bool reference(Rd *r, const Dcl **out) { return reference_in(r, IR_OP_NONE, out, NULL); }

/* `let, name "x"#2, argno 1`: made at its first use. The whole text is the key, so `x` and the second `x` differ. */
static bool variable(Rd *r, const Ty *ty, const Dcl **out) {
    skip_blanks(r);
    if (*r->p == '#') return reference(r, out);
    const char *start = r->p;
    Dcl like = {.kind = DCL_VAR, .access = DCL_PRIVATE, .file = UINT32_MAX};
    bool has_kind = take(r, "let");
    if (has_kind) like.flags |= DCL_F_LET;
    else has_kind = take(r, "var");
    uint32_t which = 1;
    if (take(r, has_kind ? ", name" : "name")) { if (!string(r, &like.name)) return false; }
    else if (!has_kind) return fail(r, "`let`, `var` or a declaration is missing here");
    if (*r->p == '#') { r->p++; if (!number32(r, &which)) return false; }
    if (take(r, ", argno")) {
        like.kind = DCL_PARAM;
        like.sub = UINT32_MAX;
        if (!take(r, "self") && !number32(r, &like.sub)) return false;
    }
    Meaning *m = find_meaning(r, KIND_VARIABLE, r->f, sv_make(start, (uint32_t)(r->p - start)));
    if (!m->meaning) {
        like.parent = r->f->decl ? r->f->decl : dcl_this_module(r->cx);
        const Dcl *made = dcl_add_fact(r->cx, &like, ty, NULL, NULL, 0, NULL, (DclIso){0});
        if (!made) return fail_at(r, start, "the variable cannot be made");
        m->meaning = made;
    }
    *out = m->meaning;
    return true;
}

/* ---- Operands and blocks ---- */

static bool value_name(Rd *r, StrView *out) {
    if (!expect(r, "%")) return false;
    *out = word(r);
    return out->len || fail(r, "the name of a value is missing here");
}

static bool define_value(Rd *r, StrView name, IrValue *v) {
    uint32_t *n = name_number(r->arena, &r->value_names, name);
    if (*n) return fail_at(r, name.ptr, "the name of the value is taken");
    *ONE_PUSH(r->arena, &r->values) = v;
    *n = r->values.count;
    return true;
}

static bool compare_type(Rd *r, const IrValue *v) {
    const char *start = r->p;
    const Ty *ty = NULL;
    if (!expect(r, "$")) return false;
    bool is_addr = take(r, "*");
    ty = meaning(r, KIND_TYPE, NULL);
    if (!ty) return false;
    return (ty == v->ty && is_addr == v->is_addr) || fail_at(r, start, "the value has another type");
}

static bool operand(Rd *r, IrValue **out) {
    StrView name;
    if (!value_name(r, &name)) return false;
    uint32_t n = *name_number(r->arena, &r->value_names, name);
    if (!n) return fail_at(r, name.ptr, "the value is not defined on every way to this place");
    *out = r->values.items[n - 1];
    return !take(r, ":") || compare_type(r, *out);
}

/* The place where operand number `at` belongs. */
static IrValue **operand_place(Rd *r, uint32_t at) {
    while (r->operands.count <= at) *ONE_PUSH(r->arena, &r->operands) = NULL;
    return &r->operands.items[at];
}

/* Any number of operands. A comma that no operand follows belongs to what comes next. */
static bool operand_list(Rd *r) {
    skip_blanks(r);
    while (*r->p == '%') {
        IrValue *v;
        if (!operand(r, &v)) return false;
        *ONE_PUSH(r->arena, &r->operands) = v;
        const char *end = r->p;
        if (!take(r, ",")) break;
        skip_blanks(r);
        if (*r->p != '%') r->p = end;
    }
    return true;
}

static bool block_name(Rd *r, StrView *out) {
    skip_blanks(r);
    const char *start = r->p;
    if (r->p[0] != 'b' || r->p[1] != 'b' || !is_digit(r->p[2])) return fail(r, "a block is missing here");
    r->p += 2;
    while (is_digit(*r->p)) r->p++;
    *out = sv_make(start + 2, (uint32_t)(r->p - start - 2));
    return true;
}

static Text *find_block(Rd *r, StrView name) {
    uint32_t n = *name_number(r->arena, &r->block_names, name);
    return n ? &r->texts.items[n - 1] : NULL;
}

static bool successor(Rd *r) {
    StrView name;
    if (!block_name(r, &name)) return false;
    const Text *to = find_block(r, name);
    if (!to) return fail_at(r, name.ptr, "there is no such block");
    IrSucc s = {to->block, r->operands.count, 0};
    if (*r->p == '(') {
        r->p++;
        if (!operand_list(r) || !expect(r, ")")) return false;
    }
    s.count = r->operands.count - s.first;
    *ONE_PUSH(r->arena, &r->succs) = s;
    return true;
}

static bool cases(Rd *r, bool with_blocks) {
    for (;;) {
        IrCase c = {0};
        const char *start = r->p;
        if (!take(r, ",")) return true;
        if (take(r, "default")) {
            c.is_default = true;
        } else if (take(r, "case")) {
            skip_blanks(r);
            if (*r->p == '#' ? !reference(r, &c.decl) : !number(r, &c.number)) return false;
            if (!expect(r, ":")) return false;
        } else {
            r->p = start;                                   /* the place in the source comes next */
            return true;
        }
        *ONE_PUSH(r->arena, &r->cases) = c;
        if (with_blocks) {
            if (!successor(r)) return false;
        } else {
            IrValue *v;
            if (!operand(r, &v)) return false;
            *ONE_PUSH(r->arena, &r->operands) = v;
        }
    }
}

/* ---- Instructions ---- */

static bool one_of(Rd *r, const char *const *names, uint32_t count, bool bracketed, uint64_t *out) {
    if (bracketed && !expect(r, "[")) return false;
    skip_blanks(r);
    const char *start = r->p;
    StrView w = word(r);
    for (uint32_t i = 0; i < count; i++) {
        if (!sv_eq_cstr(w, names[i])) continue;
        *out = i;
        return !bracketed || expect(r, "]");
    }
    return fail_at(r, start, "a word that is not known here");
}

static bool own_word(Rd *r, uint64_t *out) {
    for (*out = 0; *out < 4; ++*out) if (take(r, ir_own_names[*out])) return true;
    return fail(r, "`@owned`, `@guaranteed`, `@unowned` or `@none` is missing here");
}
/* `@guaranteed to @owned`: what the operand has, and what the result gets. */
static bool ownership(Rd *r, uint64_t *out) {
    uint64_t from;
    skip_blanks(r);
    const char *start = r->p;
    if (!own_word(r, &from) || !expect(r, "to") || !own_word(r, out)) return false;
    const IrValue *v = r->operands.count ? r->operands.items[0] : NULL;
    return !v || v->own == (IrOwn)from || fail_at(r, start, "the operand has another ownership");
}

static bool function_named(Rd *r, IrFunc **out) {
    skip_blanks(r);
    const char *start = r->p, *name;
    if (!symbol(r, &name)) return false;
    *out = ir_find_func(r->m, name);
    if (take(r, ":")) {
        const IrSig *sig;
        const GenSig *in = r->in;
        r->in = *out ? (*out)->generics : NULL;
        bool ok = signature(r, &sig);
        r->in = in;
        if (!ok) return false;
        if (!*out) *out = ir_func(r->m, name, IR_EXTERNAL, sig, NULL);
        if (!*out || (*out)->sig != sig) return fail_at(r, start, "the function has another signature");
    }
    return *out || fail_at(r, start, "no function has this symbol");
}

static bool address_type(Rd *r, const Ty **out) {
    return expect(r, "$*") && (*out = meaning(r, KIND_TYPE, NULL)) != NULL;
}

static bool global_named(Rd *r, IrGlobal **out) {
    skip_blanks(r);
    const char *start = r->p, *name;
    if (!symbol(r, &name)) return false;
    *out = ir_find_global(r->m, name);
    if (!*out) return fail_at(r, start, "no global has this symbol");
    if (!take(r, ":")) return true;
    const Ty *ty;
    skip_blanks(r);
    start = r->p;
    if (!address_type(r, &ty)) return false;
    return ty == (*out)->ty || fail_at(r, start, "the global has another type");
}

/* What the substitutions of an instruction are for. */
static const GenSig *substituted_sig(const Rd *r, IrOp op, const IrAttrs *at) {
    if (op == IR_ASSIGN_OR_INIT_OP) return NULL;            /* see assign_or_init_substs */
    if (op == IR_KEYPATH_OP) {
        return at->number < r->m->keypaths.count ? r->m->keypaths.items[at->number]->generics : NULL;
    }
    uint32_t callee = op == IR_INIT_BLOCK_STORAGE_OP ? 1 : 0;
    const IrValue *f = callee < r->operands.count ? r->operands.items[callee] : NULL;
    return f && ty_is(f->ty, TY_LFUNC) ? f->ty->as.lfunc->generics : NULL;
}

/* `<A, B>` of a Builtin function: there is no signature that they are for. */
static bool plain_substs(Rd *r, const Substs **out) {
    if (!expect(r, "<")) return false;
    r->types.count = 0;
    do {
        const Ty *ty = meaning(r, KIND_TYPE, NULL);
        if (!ty) return false;
        *ONE_PUSH(r->arena, &r->types) = ty;
    } while (take(r, ","));
    if (!expect(r, ">")) return false;
    *out = ty_substs_plain(r->cx, r->types.items, r->types.count);
    return *out || fail(r, "these are not substitutions");
}

/* Here the function that they are for comes behind them in the text. */
static bool assign_or_init_substs(Rd *r, const Substs **out) {
    const char *start = r->p, *end = end_of_line(start), *name = start;
    while ((name = strstr(name, ", init @")) && name < end && name[-1] == '"') name++;
    if (!name || name >= end) return fail(r, "`init` is missing in this instruction");
    IrFunc *f;
    r->p = name + strlen(", init ");
    if (!function_named(r, &f)) return false;
    r->p = start;
    if (!f->sig->generics) return fail(r, "the function is not generic");
    *out = meaning(r, KIND_SUBSTS, f->sig->generics);
    return *out != NULL;
}

static bool substitutions(Rd *r, IrOp op, IrAttrs *at) {
    skip_blanks(r);
    if (*r->p != '<') return true;
    if (op == IR_BUILTIN_OP || op == IR_START_ASYNC_LET_OP) return plain_substs(r, &at->subs);
    if (op == IR_ASSIGN_OR_INIT_OP) return assign_or_init_substs(r, &at->subs);
    const GenSig *sig = substituted_sig(r, op, at);
    if (!sig) return fail(r, "what gets these substitutions is not generic");
    at->subs = meaning(r, KIND_SUBSTS, sig);
    return at->subs != NULL;
}

static bool conformances(Rd *r) {
    r->confs.count = 0;
    if (!expect(r, "(")) return false;
    if (take(r, ")")) return true;
    do {
        const Conf *c = meaning(r, KIND_CONF, NULL);
        if (!c) return false;
        *ONE_PUSH(r->arena, &r->confs) = c;
    } while (take(r, ","));
    return expect(r, ")");
}

/* `$T`, `$()` for none, `($A, $B)` for several. */
static bool result_types(Rd *r) {
    r->types.count = 0;
    skip_blanks(r);
    if (*r->p == '$') {
        if (!type(r, ONE_PUSH(r->arena, &r->types))) return false;
        if (ty_is_void(r->types.items[0])) r->types.count = 0;
        return true;
    }
    if (!expect(r, "(")) return false;
    do if (!type(r, ONE_PUSH(r->arena, &r->types))) return false; while (take(r, ","));
    return expect(r, ")");
}

/* $@thick M.A.Type: the formal type and the representation. */
static bool metatype(Rd *r, IrAttrs *at) {
    const Ty *ty;
    if (!type(r, &ty)) return false;
    if (ty->kind != TY_METATYPE && ty->kind != TY_EXIST_META) return fail(r, "this is not a metatype");
    at->number = ty->meta;
    at->ty = ty_metatype_as(r->cx, ty, TY_META_NONE);
    return true;
}

static bool system_version(Rd *r, uint64_t *out) {
    uint64_t major = 0, minor = 0, patch = 0;
    if (!number(r, &major) || !expect(r, ".") || !number(r, &minor) || !expect(r, ".") || !number(r, &patch)) {
        return false;
    }
    if (major > 0xFFFFFFFF || minor > 255 || patch > 255) return fail(r, "this is not a version");
    *out = major << 16 | minor << 8 | patch;
    return true;
}

static bool digits(Rd *r, StrView *out) {
    skip_blanks(r);
    const char *start = r->p;
    if (*r->p == '-') r->p++;
    while (is_digit(*r->p)) r->p++;
    *out = sv_make(start, (uint32_t)(r->p - start));
    return is_digit(r->p[-1]) || fail(r, "a number is missing here");
}

/* "00FF" */
static bool byte_string(Rd *r, StrView *out) {
    if (!string(r, out)) return false;
    char *bytes = one_alloc(r->arena, (size_t)out->len / 2 + 1);
    for (uint32_t i = 0; i < out->len; i++) {
        int digit = hex_digit(out->ptr[i]);
        if (digit < 0 || out->len % 2) return fail(r, "two hexadecimal digits for each byte are needed");
        bytes[i / 2] = (char)((unsigned char)bytes[i / 2] << 4 | digit);
    }
    *out = sv_make(bytes, out->len / 2);
    return true;
}

/* `$type`, `$*type` or `type`. */
static bool written_type(Rd *r, char before, const Ty **out) {
    if (before == '&') return address_type(r, out);
    return before == '\'' ? (*out = meaning(r, KIND_TYPE, NULL)) != NULL : type(r, out);
}

/* The signature that a call is written with. It is the callee's, or the call's own if that is a variadic C function. */
static bool called_signature(Rd *r, IrOp op, IrAttrs *at) {
    skip_blanks(r);
    const char *start = r->p;
    const IrSig *sig;
    if (!signature(r, &sig)) return false;
    const Ty *callee = r->operands.count ? r->operands.items[0]->ty : NULL;
    if (!ty_is(callee, TY_LFUNC)) return fail_at(r, start, "what is called is not a function");
    const IrSig *declared = callee->as.lfunc;
    if (sig == declared) return true;
    bool own = op != IR_PARTIAL_APPLY_OP && declared->foreign && declared->foreign->variadic;
    if (own) at->sig = sig;
    return own || fail_at(r, start, "the function that is called has another signature");
}

static bool method(Rd *r, IrOp op, IrAttrs *at) {
    bool allocating = false;
    if (!reference_in(r, op, &at->decl, &allocating)) return false;
    if (allocating && (ir_op_need(op)->allowed & IR_ATTR('L'))) at->flags |= IR_F_ALLOCATING;
    return true;
}

static bool access_word(Rd *r, IrAttrs *at) {
    if (take(r, "mutable_access")) at->flags |= IR_F_MUTABLE;
    else if (!take(r, "immutable_access")) return fail(r, "`mutable_access` or `immutable_access` is missing here");
    return true;
}

static bool element(Rd *r, IrOp op, char c, char before, IrAttrs *at) {
    switch (c) {
    case 'T': return written_type(r, before, &at->ty);
    case 'U': return written_type(r, before, &at->ty2);
    case 'W': return metatype(r, at);
    case 'P': return signature(r, &at->sig);
    case 'R': return result_types(r);
    case 'J': return called_signature(r, op, at);
    case 'D': return method(r, op, at);
    case 'L': return access_word(r, at);
    case 'V': return variable(r, at->ty ? at->ty : r->operands.count ? r->operands.items[0]->ty : NULL, &at->decl);
    case 'S': return substitutions(r, op, at);
    case 'C': return conformances(r);
    case 'F': return function_named(r, &at->func);
    case 'H': return function_named(r, &at->func2);
    case 'G': return global_named(r, &at->global);
    case 'I': return number32(r, &at->index);
    case 'N': return number(r, &at->number);
    case 'X':
        if (op == IR_STRING_LITERAL_OP && at->number == IR_STR_BYTES) return byte_string(r, &at->text);
        return string(r, &at->text);
    case 'Z': return digits(r, &at->text);
    case 'Y': return hex_number(r, &at->number);
    case 'O': return op == IR_UNCHECKED_OWNERSHIP_OP ? ownership(r, &at->number) : system_version(r, &at->number);
    case 'A':
        if (!one_of(r, ir_access_names, 4, true, &at->number)) return false;
        take(r, "[static]");
        return true;
    case 'M':
        if (op == IR_DESTROY_NOT_ESCAPED_OP) { at->number = 1; return expect(r, "[objc]"); }
        if (op == IR_MARK_UNINIT_OP) return one_of(r, ir_uninit_names, 5, true, &at->number);
        if (op == IR_COND_BR_OP) return one_of(r, ir_known_names, 3, true, &at->number);
        return one_of(r, ir_move_names, 4, true, &at->number);
    case 'Q': return one_of(r, ir_take_names, 3, false, &at->number);
    case 'E': return one_of(r, ir_string_names, 5, false, &at->number);
    case 'B': return successor(r);
    case 'K': return cases(r, (ir_op_info[op].flags & IR_OPF_TERM) != 0);
    default: {
        IrValue *v;
        if (!operand(r, &v)) return false;
        *operand_place(r, (uint32_t)(c - '1')) = v;
        return true;
    }
    }
}

static bool is_element(char c) { return (c >= 'A' && c <= 'Z') || (c >= '1' && c <= '9'); }

/* Whether the text goes on with the part in braces: its fixed text, and then something its first element can be. */
static bool part_follows(Rd *r, const char *s) {
    const char *start = r->p;
    char fixed[32];
    size_t n = 0;
    while (!is_element(*s) && n + 1 < sizeof fixed) fixed[n++] = *s++;
    while (n && fixed[n - 1] == ' ') n--;
    fixed[n] = 0;
    bool follows = !n || take(r, fixed);
    skip_blanks(r);
    if (follows && *s == 'V') follows = *r->p == '#' || take(r, "let") || take(r, "var") || take(r, "name");
    if (follows && strchr("TUPJR", *s)) follows = *r->p == '$';
    if (follows && *s == 'M') follows = *r->p == '[';
    if (follows && *s >= '1' && *s <= '9') follows = *r->p == '%';
    if (follows && *s == 'B') follows = r->p[0] == 'b' && r->p[1] == 'b';
    r->p = start;
    return follows;
}

static bool fixed_text(Rd *r, char c) {
    if (c == ' ') { skip_blanks(r); return true; }
    if (is_lower(c) ? *r->p != c : (skip_blanks(r), *r->p != c)) {
        return fail(r, one_printf(r->arena, "`%c` is missing here", c));
    }
    r->p++;
    return true;
}

static void flag_word(Rd *r, const char *s, const char *end, IrAttrs *at) {        /* s .. end: `[word]` */
    char flag[24];
    snprintf(flag, sizeof flag, "%.*s", (int)(end - s) + 1, s);
    if (take(r, flag)) at->flags |= ir_flag_named(s + 1, (uint32_t)(end - s - 1));
}

static bool pattern(Rd *r, IrOp op, IrAttrs *at) {
    char before = 0;
    for (const char *s = ir_syntax[op]; *s; before = *s++) {
        if (*s == '}' || *s == '\'' || *s == '&') continue;
        if (*s == '{') {
            if (!part_follows(r, s + 1)) s = strchr(s, '}');
        } else if (*s == '[' && *strpbrk(s, " ]") == ']') {
            const char *end = strchr(s, ']');
            flag_word(r, s, end, at);
            s = end;
        } else if (*s == '~') {
            bool parens = take(r, "(");
            if (!operand_list(r) || (parens && !expect(r, ")"))) return false;
        } else if (*s == '*' && s[1] != ' ') {
            if (!operand_list(r)) return false;
        } else if (is_element(*s)) {
            if (!element(r, op, *s, before, at)) return false;
        } else if (!fixed_text(r, *s)) {
            return false;
        }
    }
    return true;
}

static bool location(Rd *r, SrcLoc *loc) {
    return number32(r, &loc->line) && expect(r, ":") && number32(r, &loc->col);
}

static bool result_names(Rd *r) {
    r->results.count = 0;
    skip_blanks(r);
    if (*r->p == '%') return value_name(r, ONE_PUSH(r->arena, &r->results)) && expect(r, "=");
    if (*r->p != '(') return true;
    r->p++;
    if (take(r, ")")) return expect(r, "=");
    do if (!value_name(r, ONE_PUSH(r->arena, &r->results))) return false; while (take(r, ","));
    return expect(r, ")") && expect(r, "=");
}

/* The builder finds what is wrong; its words are those of the refusal. A reader that fails leaves none behind. */
static bool built(Rd *r, uint32_t mark, const char *start) {
    if (one_clean_since(r->cx, mark)) return true;
    const char *text = r->cx->refusals.items[r->cx->refusals.count - 1].text;
    r->cx->refusals.count = mark;
    return fail_at(r, start, text);
}

/* Everything that is not written because it follows from the rest. */
static void complete(Rd *r, IrOp op, IrAttrs *at) {
    at->confs = r->confs.items; at->conf_count = r->confs.count;
    at->cases = r->cases.items; at->case_count = r->cases.count;
    at->succs = r->succs.items; at->succ_count = r->succs.count;
    uint32_t own = at->succ_count ? at->succs[0].first : r->operands.count;
    const Ty *callee = own ? r->operands.items[0]->ty : NULL;
    for (uint32_t i = 0; i < own; i++) if (!r->operands.items[i]) return;       /* the builder says so */
    if (ir_is_call(op) && ty_is(callee, TY_LFUNC) && callee->as.lfunc->async) at->flags |= IR_F_AWAIT;
    ir_fill(r->cx, op, r->operands.items, own, r->in, at);
}

/* The type behind ` to ` where the builder knows it anyway. */
static bool same_results(Rd *r, const IrInst *i, const char *start) {
    if (!r->types.count) return true;
    bool same = r->types.count == i->result_count;
    for (uint32_t n = 0; same && n < i->result_count; n++) same = r->types.items[n] == i->results[n]->ty;
    return same || fail_at(r, start, "the result has another type");
}

static bool instruction(Rd *r, IrB *b) {
    if (!result_names(r)) return false;
    skip_blanks(r);
    const char *start = r->p;
    IrOp op = ir_find_op(word(r));
    if (!op || !ir_syntax[op]) return fail_at(r, start, "no instruction has this name");
    IrAttrs at = {0};
    r->operands.count = r->cases.count = r->succs.count = r->confs.count = r->types.count = 0;
    if (op == IR_PARTIAL_APPLY_OP) take(r, "[callee_guaranteed]");         /* SIL says so always */
    if (take(r, "[implicit]")) at.flags |= IR_F_IMPLICIT;
    if (take(r, "[flags=")) {
        uint64_t flags;
        const char *digits = r->p;
        if (!hex_number(r, &flags) || !expect(r, "]")) return false;
        if (flags & ~(uint64_t)(ir_op_need(op)->flags & ~(uint32_t)IR_F_AWAIT)) {
            return fail_at(r, digits, "a flag that this instruction does not have");
        }
        at.flags |= (uint32_t)flags;
    }
    if (!pattern(r, op, &at)) return false;
    b->loc = one_no_loc();
    if (take(r, ", loc") && !location(r, &b->loc)) return false;
    if (!at_end_of_line(r)) return fail(r, "the instruction should end here");

    complete(r, op, &at);
    bool gives_types = op == IR_BUILTIN_OP || op == IR_OBJC_PROTOCOL_OP;
    uint32_t mark = one_mark(r->cx);
    const IrInst *i = irb_inst(b, op, r->operands.items, r->operands.count, &at, r->types.items,
                               gives_types ? r->types.count : 0);
    if (!built(r, mark, start) || !same_results(r, i, start)) return false;
    if (i->result_count != r->results.count) return fail_at(r, start, "the instruction has another number of results");
    for (uint32_t n = 0; n < i->result_count; n++) {
        if (!define_value(r, r->results.items[n], i->results[n])) return false;
    }
    return true;
}

/* ---- Bodies ---- */

static bool is_block_head(const char *p) { return p[0] == 'b' && p[1] == 'b' && is_digit(p[2]); }

/* Finds the blocks of a body, up to the line that begins with `}`. */
static bool find_blocks(Rd *r) {
    r->texts.count = 0;
    for (;;) {
        skip_lines(r);
        if (*r->p == '}') { r->p++; return true; }
        if (*r->p == 0) return fail(r, "the end of the function is missing");
        if (is_block_head(r->p)) {
            StrView name;
            block_name(r, &name);
            uint32_t *n = name_number(r->arena, &r->block_names, name);
            if (*n) return fail_at(r, name.ptr, "the name of the block is taken");
            *ONE_PUSH(r->arena, &r->texts) = (Text){.params = r->p};
            *n = r->texts.count;
        } else if (r->texts.count) {
            Text *t = &r->texts.items[r->texts.count - 1];
            if (!t->body) t->body = r->p;
            t->last = r->p;
        } else {
            return fail(r, "a function begins with a block");
        }
        r->p = end_of_line(r->p);
    }
}

/* The next block named in a line, from `*p` on. Text in quotes and names that merely contain `bb` do not count. */
static Text *next_successor(Rd *r, const char **p) {
    const char *q = *p;
    if (!q) return NULL;
    for (; *q && *q != '\n'; q++) {
        if (*q == '"') {
            for (q++; *q && *q != '"' && *q != '\n'; q++) if (*q == '\\' && q[1]) q++;
            if (*q != '"') break;
        } else if (is_block_head(q) && !is_ident(q[-1]) && !strchr(".%@#", q[-1])) {
            const char *start = q + 2;
            for (q = start; is_digit(*q); q++) {}
            /* `bb1:` is a label in the type of a tuple */
            Text *t = *q == ':' ? NULL : find_block(r, sv_make(start, (uint32_t)(q - start)));
            if (t) { *p = q; return t; }
            q--;
        }
    }
    *p = NULL;
    return NULL;
}

typedef struct Visit { Text *text; const char *rest; } Visit;

/* Adds the blocks that can be reached from `root` to `order`, each after the blocks that dominate it. */
static void visit_from(Rd *r, Text *root, Text **order, uint32_t *count, Visit *stack) {
    if (root->seen) return;
    uint32_t depth = 0, first = *count;
    root->seen = true;
    stack[depth++] = (Visit){root, root->last};
    while (depth) {
        Visit *v = &stack[depth - 1];
        Text *next = next_successor(r, &v->rest);
        if (!next) {
            order[(*count)++] = v->text;
            depth--;
        } else if (!next->seen) {
            next->seen = true;
            stack[depth++] = (Visit){next, next->last};
        }
    }
    for (uint32_t a = first, b = *count - 1; a < b; a++, b--) {
        Text *t = order[a];
        order[a] = order[b];
        order[b] = t;
    }
}

static Text **reading_order(Rd *r) {
    uint32_t n = r->texts.count, count = 0;
    Text **order = ONE_NEW_N(r->arena, Text *, n);
    Visit *stack = ONE_NEW_N(r->arena, Visit, n);
    visit_from(r, &r->texts.items[0], order, &count, stack);
    if (count == n) return order;
    /* Blocks that nothing reaches: first those without a predecessor, then circles. */
    for (uint32_t i = 0; i < n; i++) {
        const char *rest = r->texts.items[i].last;
        for (Text *t; (t = next_successor(r, &rest));) t->preds++;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!r->texts.items[i].preds) visit_from(r, &r->texts.items[i], order, &count, stack);
    }
    for (uint32_t i = 0; i < n; i++) visit_from(r, &r->texts.items[i], order, &count, stack);
    return order;
}

typedef struct Param { StrView name; const Ty *ty; bool is_addr; IrOwn own; } Param;

static bool block_param(Rd *r, Param *out) {
    if (!value_name(r, &out->name) || !expect(r, ":")) return false;
    out->own = take(r, "@owned") ? IR_OWNED : take(r, "@guaranteed") ? IR_GUARANTEED
             : take(r, "@unowned") ? IR_UNOWNED : IR_NONE;
    if (!expect(r, "$")) return false;
    out->is_addr = take(r, "*");
    out->ty = meaning(r, KIND_TYPE, NULL);
    return out->ty != NULL;
}

/* The parameters of the entry block are there already, made from the signature; the text has to agree. */
static bool block_params(Rd *r, IrB *b, const Text *t, bool is_entry) {
    uint32_t count = 0;
    r->p = t->params;
    if (*r->p == '(') {
        r->p++;
        do {
            const char *start = r->p;
            Param p;
            if (!block_param(r, &p)) return false;
            IrValue *v;
            if (!is_entry) {
                v = irb_param(b, t->block, p.ty, p.is_addr, p.own);
            } else if (count < t->block->params.count) {
                v = t->block->params.items[count];
                if (ir_same_behind(r->cx, v->ty, p.ty)) v->ty = p.ty;
                if (v->ty != p.ty || v->is_addr != p.is_addr || v->own != p.own) {
                    return fail_at(r, start, "the parameter does not fit the signature of the function");
                }
            } else {
                return fail_at(r, start, "more parameters than in the signature of the function");
            }
            if (!define_value(r, p.name, v)) return false;
            count++;
        } while (take(r, ","));
        if (!expect(r, ")")) return false;
    }
    if (is_entry && count != t->block->params.count) {
        return fail(r, "fewer parameters than in the signature of the function");
    }
    return expect(r, ":") && (at_end_of_line(r) || fail(r, "the line should end here"));
}

static bool block_body(Rd *r, IrB *b, const Text *t) {
    if (!t->body) return true;
    irb_at(b, t->block);
    for (r->p = t->body;;) {
        const char *start = r->p;
        if (!b->block) return fail(r, "the block has ended already");
        if (!instruction(r, b)) return false;
        if (start == t->last) return true;
        skip_lines(r);
    }
}

static bool body(Rd *r, IrFunc *f) {
    r->f = f;
    r->in = f->generics;
    forget_names(&r->value_names);
    forget_names(&r->block_names);
    r->values.count = 0;
    if (!find_blocks(r)) return false;
    const char *end = r->p;
    f->is_declaration = false;
    if (r->texts.count) {
        bool refused = f->refused;
        IrB b = ir_builder(f);
        r->texts.items[0].block = b.block;
        for (uint32_t i = 1; i < r->texts.count; i++) r->texts.items[i].block = irb_block(&b);
        for (uint32_t i = 0; i < r->texts.count; i++) {
            if (!block_params(r, &b, &r->texts.items[i], i == 0)) return false;
        }
        Text **order = reading_order(r);
        for (uint32_t i = 0; i < r->texts.count; i++) if (!block_body(r, &b, order[i])) return false;
        f->refused = refused;
    }
    r->p = end;
    r->in = NULL;
    return true;
}

/* Ids of opened types are in the text; the next new one comes behind them. */
static void count_opened(IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            uint32_t id = 0;
            const Ty *t = i->at.ty;
            if (i->op == IR_OPEN_PACK_ELEMENT_OP) id = i->at.index + 1;
            while (ty_is(t, TY_METATYPE)) t = t->as.inner;
            if (ty_is(t, TY_OPENED)) id = t->as.opened.id + 1;
            if (id > f->opened_count) f->opened_count = id;
        }
    }
}

/* ---- Functions, globals, key paths ---- */

typedef struct Item {
    enum { ITEM_FUNC, ITEM_GLOBAL, ITEM_KEYPATH } kind;
    IrFunc *func;
    IrGlobal *global;
    const GenSig *generics;            /* of a key path */
    const char *text;                  /* what the second walk reads */
    const char *rest;                  /* of a global: behind its type; `text` is its attributes then */
} Item;
typedef ONE_VEC(Item) Items;

static bool linkage_word(Rd *r, IrLinkage *out) {
    static const struct { const char *name; IrLinkage linkage; } names[] = {
        {"public", IR_PUBLIC}, {"non_abi", IR_PUBLIC_NON_ABI}, {"hidden", IR_HIDDEN}, {"shared", IR_SHARED},
        {"private", IR_PRIVATE}, {"external", IR_EXTERNAL},
    };
    for (uint32_t i = 0; i < sizeof names / sizeof *names; i++) {
        if (take(r, names[i].name)) { *out = names[i].linkage; return true; }
    }
    return false;
}

static bool function_attribute(Rd *r, IrFunc *f, bool *own_generics) {
    if (take(r, "ossa]")) return true;
    if (take(r, "canonical]")) { f->stage = IR_CANONICAL; return true; }
    if (take(r, "raw]")) { f->stage = IR_RAW; return true; }
    if (take(r, "weak_imported]")) { f->linkage = IR_EXTERNAL_WEAK; return true; }
    if (take(r, "thunk]")) return f->is_thunk = true;
    if (take(r, "transparent]")) return f->is_transparent = true;
    if (take(r, "dynamically_replacable]")) return f->is_dynamic_replaceable = true;
    if (take(r, "refused]")) return f->refused = true;
    if (take(r, "loc=")) return location(r, &f->loc) && expect(r, "]");
    if (take(r, "end=")) return location(r, &f->end) && expect(r, "]");
    if (take(r, "decl=")) return reference(r, &f->decl) && expect(r, "]");
    if (take(r, "generics=")) {
        const char *why = NULL;
        *own_generics = true;
        if (take(r, "none")) return expect(r, "]");
        f->generics = ty_parse_sig(r->cx, &r->p, &why);
        return f->generics ? expect(r, "]") : fail(r, why ? why : "this is not a generic signature");
    }
    return fail(r, "an unknown attribute of a function");
}

/* Moves behind a body without reading it. */
static bool skip_body(Rd *r) {
    for (;;) {
        r->p = end_of_line(r->p);
        if (*r->p == 0) return fail(r, "the end of the function is missing");
        r->p++;
        skip_blanks(r);
        if (*r->p == '}') { r->p++; return true; }
    }
}

static bool function_head(Rd *r, Items *items) {
    const IrLinkage unsaid = IR_EXTERNAL_WEAK + 1;
    IrFunc said = {.linkage = unsaid, .stage = r->stage};
    bool own_generics = false;
    linkage_word(r, &said.linkage);
    while (take(r, "[")) if (!function_attribute(r, &said, &own_generics)) return false;
    skip_blanks(r);
    const char *start = r->p, *name;
    const IrSig *sig;
    if (!symbol(r, &name) || !expect(r, ":")) return false;
    r->in = said.generics;                 /* of a closure: the parameters of the functions around it */
    bool ok = signature(r, &sig);
    r->in = NULL;
    if (!ok) return false;
    if (ir_find_func(r->m, name)) return fail_at(r, start, "a second function with this symbol");
    bool has_body = take(r, "{");
    if (said.linkage == unsaid) said.linkage = has_body ? IR_PUBLIC : IR_EXTERNAL;
    uint32_t mark = one_mark(r->cx);
    IrFunc *f = ir_func(r->m, name, said.linkage, sig, said.decl);
    if (!built(r, mark, start)) return false;
    f->stage = said.stage;
    f->is_thunk = said.is_thunk;
    f->is_transparent = said.is_transparent;
    f->is_dynamic_replaceable = said.is_dynamic_replaceable;
    f->refused = said.refused;
    f->loc = said.loc;
    f->end = said.end;
    if (own_generics) f->generics = said.generics;
    if (!has_body) return at_end_of_line(r) || fail(r, "`{` or the end of the line is missing here");
    *ONE_PUSH(r->arena, items) = (Item){.kind = ITEM_FUNC, .func = f, .text = r->p};
    return skip_body(r);
}

/* The symbols of functions wait for the second walk, `late`, when all functions are known. */
static bool global_attribute(Rd *r, IrGlobal *g, bool late) {
    const char *unused;
    if (take(r, "let]")) return g->is_let = true;
    if (take(r, "static]")) return g->is_static = true;
    if (take(r, "used]")) return g->is_used = true;
    if (take(r, "weak_imported]")) { g->linkage = IR_EXTERNAL_WEAK; g->is_declaration = true; return true; }
    if (take(r, "declaration]")) return g->is_declaration = true;
    if (take(r, "definition]")) { g->is_declaration = false; return true; }
    bool ok = take(r, "addressor=") ? (late ? function_named(r, &g->addressor) : symbol(r, &unused))
            : take(r, "once=") ? (late ? function_named(r, &g->init_once) : symbol(r, &unused))
            : take(r, "token=") ? symbol(r, &g->token)
            : take(r, "section=") ? string(r, &g->section)
            : take(r, "decl=") ? reference(r, &g->decl) : fail(r, "an unknown attribute of a global");
    return ok && expect(r, "]");
}

static bool global_head(Rd *r, Items *items) {
    IrGlobal said = {.linkage = IR_PUBLIC};
    linkage_word(r, &said.linkage);
    said.is_declaration = said.linkage == IR_EXTERNAL;
    const char *attributes = r->p;
    while (take(r, "[")) if (!global_attribute(r, &said, false)) return false;
    skip_blanks(r);
    const char *start = r->p, *name;
    if (!symbol(r, &name) || !expect(r, ":") || !type(r, &said.ty)) return false;
    if (ir_find_global(r->m, name)) return fail_at(r, start, "a second global with this symbol");
    uint32_t mark = one_mark(r->cx);
    IrGlobal *g = ir_global(r->m, name, said.linkage, said.ty, said.decl);
    if (!built(r, mark, start)) return false;
    g->is_let = said.is_let;
    g->is_static = said.is_static;
    g->is_used = said.is_used;
    g->section = said.section;
    g->is_declaration = said.is_declaration;
    *ONE_PUSH(r->arena, items) = (Item){.kind = ITEM_GLOBAL, .global = g, .text = attributes, .rest = r->p};
    r->p = end_of_line(r->p);
    return true;
}

static bool global_rest(Rd *r, IrGlobal *g, const char *rest) {
    while (take(r, "[")) if (!global_attribute(r, g, true)) return false;
    r->p = rest;
    if (take(r, ", bytes")) {
        StrView bytes;
        if (!byte_string(r, &bytes)) return false;
        g->bytes = (const uint8_t *)bytes.ptr;
        g->byte_count = bytes.len;
    }
    ONE_VEC(IrGlobalRef) refs = {0};
    while (take(r, ", at")) {
        uint64_t at;
        IrGlobalRef *ref = ONE_PUSH(r->arena, &refs);
        if (!number(r, &at) || !function_named(r, &ref->func)) return false;
        if (!ref->func) return fail(r, "no function has this symbol");
        ref->at = (uint32_t)at;
    }
    g->refs = refs.items;
    g->ref_count = refs.count;
    return at_end_of_line(r) || fail(r, "the line should end here");
}

static bool key_path_head(Rd *r, Items *items) {
    uint64_t n;
    const char *start = r->p, *why = NULL;
    if (!number(r, &n)) return false;
    if (n != r->m->keypaths.count) return fail_at(r, start, "key paths are numbered from 0 in their order");
    IrKeyPath kp = {0};
    skip_blanks(r);
    if (*r->p == '<') {
        kp.generics = ty_parse_sig(r->cx, &r->p, &why);
        if (!kp.generics) return fail(r, why ? why : "this is not a generic signature");
    }
    ir_add_keypath(r->m, &kp);                              /* its parts are filled in by the second walk */
    *ONE_PUSH(r->arena, items) = (Item){.kind = ITEM_KEYPATH, .generics = kp.generics, .text = r->p};
    return skip_body(r);
}

static bool key_path_args(Rd *r, IrKeyPathPart *part) {
    ONE_VEC(const Ty *) args = {0};
    if (!expect(r, "(")) return false;
    do if (!type(r, ONE_PUSH(r->arena, &args))) return false; while (take(r, ","));
    if (!expect(r, ")")) return false;
    part->arg_types = args.items;
    part->arg_count = args.count;
    if (!take(r, "conforms")) return true;
    if (!conformances(r)) return false;
    if (r->confs.count != args.count) return fail(r, "one conformance for each argument is needed");
    const Conf **hashable = ONE_NEW_N(r->arena, const Conf *, args.count);
    memcpy(hashable, r->confs.items, sizeof *hashable * args.count);
    part->hashable = hashable;
    return true;
}

static bool key_path_part(Rd *r, IrKeyPathPart *part) {
    static const char *const kinds[] = {"stored", "gettable", "settable", "chain", "force", "wrap", "tuple"};
    uint64_t kind;
    if (!one_of(r, kinds, 7, false, &kind)) return false;
    part->kind = kind;
    skip_blanks(r);
    if (*r->p == '#') {
        const GenSig *sig = NULL;
        if (!reference(r, &part->decl)) return false;
        skip_blanks(r);
        if (*r->p == '<') {
            if (!dcl_sig(r->cx, part->decl, &sig) || !sig) return fail(r, "the declaration is not generic");
            if (!(part->subs = meaning(r, KIND_SUBSTS, sig))) return false;
        }
    }
    if (!expect(r, ":") || !type(r, &part->ty)) return false;
    while (take(r, ",")) {
        bool ok = take(r, "index") ? number32(r, &part->index)
                : take(r, "get") ? function_named(r, &part->getter)
                : take(r, "set") ? function_named(r, &part->setter)
                : take(r, "equals") ? function_named(r, &part->equals)
                : take(r, "hash") ? function_named(r, &part->hash)
                : take(r, "args") ? key_path_args(r, part) : fail(r, "an unknown property of a key path");
        if (!ok) return false;
    }
    return at_end_of_line(r) || fail(r, "the line should end here");
}

static bool key_path_rest(Rd *r, const GenSig *generics, uint32_t number) {
    IrKeyPath *kp = ONE_NEW(r->arena, IrKeyPath);
    ONE_VEC(IrKeyPathPart) parts = {0};
    kp->generics = r->in = generics;
    if (!type(r, &kp->root) || !expect(r, "to") || !type(r, &kp->value) || !expect(r, "{")) return false;
    for (skip_lines(r); *r->p != '}'; skip_lines(r)) {
        if (!key_path_part(r, ONE_PUSH(r->arena, &parts))) return false;
    }
    kp->parts = parts.items;
    kp->part_count = parts.count;
    r->m->keypaths.items[number] = kp;
    r->in = NULL;
    return true;
}

/* ---- The module ---- */

/* The brace that closes a block of Swift source, or NULL. Strings, comments and regular expressions may contain others,
 * and only the lexer knows them all. */
static const char *closing_brace(const char *p) {
    size_t len = strlen(p);
    Lexer lex;
    lexer_init(&lex, p, len < UINT32_MAX ? (uint32_t)len : UINT32_MAX);
    uint32_t depth = 1;
    for (Token t = lexer_next(&lex); t.kind != TOK_EOF; t = lexer_next(&lex)) {
        if (t.kind == TOK_LBRACE) depth++;
        else if (t.kind == TOK_RBRACE && --depth == 0) return p + t.start;
    }
    return NULL;
}

/* `why` is "line:col: reason", counted from `start`. */
static bool bad_declarations(Rd *r, const char *start, const char *why) {
    unsigned line = 1, col = 1;
    int used = 0;
    if (sscanf(why, "%u:%u: %n", &line, &col, &used) != 2) used = 0;
    const char *p = start;
    for (; line > 1 && *p; line--) p = end_of_line(p) + (*end_of_line(p) ? 1 : 0);
    if (col > (size_t)(end_of_line(p) - p) + 1) col = 1;
    return fail_at(r, p + col - 1, why + used);
}

static bool declarations(Rd *r) {
    OneCx *cx = r->cx;
    const char *start = r->p, *end = closing_brace(start);
    if (r->m->names->decls.ptr) return fail(r, "a file has only one block of declarations");
    if (!end) return fail(r, "the end of the declarations is missing");
    uint32_t len = (uint32_t)(end - start);
    const char *why = NULL;
    SourceFile *file = one_parse_decls(cx, sv_make(start, len), &why);
    if (!file) return bad_declarations(r, start, why);
    if (cx->file < cx->module->file_count) cx->module->files[cx->file].source = file;
    cx->source = file;
    uint32_t mark = one_mark(cx);
    if (!dcl_add_source(cx, file, cx->file)) {
        return built(r, mark, start) ? fail(r, "the declarations are not understood") : false;
    }
    r->m->names->decls = arena_copy_sv(cx->module->arena, sv_make(start, len));
    r->p = end + 1;
    return true;
}

/* opaque @"M.shape()"#"<type>" { "M.Circle" } */
static bool opaque_line(Rd *r) {
    IrRef ref = {.full = true};
    ONE_VEC(const Ty *) types = {0};
    if (!expect(r, "@")) return false;
    const char *start = r->p;
    if (!string(r, &ref.name)) return false;
    if (*r->p == '#') { r->p++; if (!string(r, &ref.type)) return false; }
    const Dcl *owner = ir_find_ref(r->cx, &ref);
    if (!owner) return fail_at(r, start, "no such declaration, or more than one");
    const GenSig *in = NULL;
    if (!dcl_sig(r->cx, owner, &in)) return fail_at(r, start, "the signature of the declaration is not known");
    if (!expect(r, "{")) return false;
    do {
        const char *quote = r->p, *why = NULL;
        StrView text;
        if (!string(r, &text)) return false;
        const char *p = text.ptr;
        const Ty *ty = ty_parse(r->cx, &p, in, &why);
        if (!ty_known(ty) || *p) return fail_at(r, quote, why ? why : "this is not a type");
        *ONE_PUSH(r->arena, &types) = ty;
    } while (take(r, ","));
    if (!dcl_set_opaque(r->cx, owner, types.items, types.count)) {
        return fail_at(r, start, "the declaration has another number of opaque results");
    }
    *ONE_PUSH(r->arena, &r->m->names->opaques) = (IrOpaque){owner, types.items, types.count};
    return expect(r, "}");
}

static bool stage_line(Rd *r) {
    r->stage = take(r, "canonical") ? IR_CANONICAL : IR_RAW;
    return r->stage == IR_CANONICAL || expect(r, "raw");
}

static bool first_walk(Rd *r, Items *items) {
    for (skip_lines(r); *r->p; skip_lines(r)) {
        bool ok = take(r, "decls {") ? declarations(r)
                : take(r, "opaque") ? opaque_line(r)
                : take(r, "sil_stage") ? stage_line(r)
                : take(r, "sil_global") ? global_head(r, items)
                : take(r, "sil_keypath") ? key_path_head(r, items)
                : take(r, "sil") ? function_head(r, items)
                : fail(r, "`decls`, `sil`, `sil_global` or `sil_keypath` is missing here");
        if (!ok) return false;
    }
    return true;
}

static bool second_walk(Rd *r, const Items *items) {
    /* Instructions ask for the generic signature of a key path, functions for nothing of the kind: any order works. */
    uint32_t key_paths = 0;
    for (uint32_t i = 0; i < items->count; i++) {
        const Item *item = &items->items[i];
        r->p = item->text;
        bool ok = item->kind == ITEM_FUNC ? body(r, item->func)
                : item->kind == ITEM_GLOBAL ? global_rest(r, item->global, item->rest)
                : key_path_rest(r, item->generics, key_paths++);
        if (!ok) return false;
        if (item->kind == ITEM_FUNC) count_opened(item->func);
    }
    return true;
}

static const char *placed(const Rd *r, const char *text) {
    uint32_t line = 1;
    const char *start = text;
    for (const char *p = text; p < r->why_at; p++) if (*p == '\n') { line++; start = p + 1; }
    return one_printf(r->arena, "%u:%u: %s", line, (uint32_t)(r->why_at - start) + 1, r->why);
}

IrModule *ir_parse(OneCx *cx, const char *text, const char **why) {
    Rd r = {.cx = cx, .arena = cx->arena, .p = text, .m = ir_module_new(cx)};
    Items items = {0};
    uint32_t mark = one_mark(cx);
    if (first_walk(&r, &items) && second_walk(&r, &items)) return r.m;
    cx->refusals.count = mark;
    *why = placed(&r, text);
    return NULL;
}
