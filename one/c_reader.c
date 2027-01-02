/* c_reader.c: see c_reader.h. The splitter, the declaration parser, layouts and constant expressions. */
#include "c_reader_int.h"
#include "c_fp.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef ONE_VEC(Tok) Toks;

enum { ORDINARY = 0, TAG, PROTOCOL };                             /* what names stand apart from each other */

typedef struct NameEntry { StrView name; uint32_t decl, next; uint8_t space, rank; } NameEntry;

typedef struct PackChange { const char *from; uint32_t pack; } PackChange;       /* `#pragma pack` in the text */
typedef struct PackSlot { StrView label; uint32_t pack; } PackSlot;
typedef struct ExtnameEntry { StrView name; const char *from, *symbol; uint32_t next; } ExtnameEntry;
#define PACK_ODD UINT32_MAX                                /* a line that is not understood was the last one */

struct CrReader {
    Arena *arena;
    ONE_VEC(CrDecl) decls;
    ONE_VEC(StrView) files;
    uint32_t *file_slots, file_cap;    /* index + 1, by name */
    ONE_VEC(NameEntry) names;
    uint32_t *buckets, bucket_count;
    ONE_VEC(CrRecord *) records;   /* those with a tag */
    ONE_VEC(CrEnum *) enums;
    uint32_t *tag_slots, tag_cap;  /* index + 1 into records or enums, which one: the lowest bit */
    const ClangText *text;
    uint32_t *macro_slots, macro_cap;
    struct MacroState *macros;     /* by number; NULL: none was asked for */
    const char *platform;          /* as `availability` names it: ios, macos */
    ONE_VEC(PackChange) pack_changes;  /* in the order of the text */
    ONE_VEC(ExtnameEntry) extnames;    /* `#pragma redefine_extname` entries, prepended per bucket */
    uint32_t *extname_buckets, extname_cap;
    /* while splitting */
    ONE_VEC(PackSlot) packs;
    uint32_t pack, file;
    bool nonnull, audited;
    CrFloat fp;
};

/* ---- Tokens ---- */

static bool is_word(char c) { return isalnum((unsigned char)c) || c == '_' || c == '$'; }

bool cp_is(const Tok *t, const char *s) { return t->kind && t->kind != 's' && sv_eq_cstr(t->s, s); }

static uint32_t *file_slot(const CrReader *r, StrView name) {
    uint32_t at = sv_hash(name) * 2654435761u & (r->file_cap - 1);
    while (r->file_slots[at] && !sv_eq(r->files.items[r->file_slots[at] - 1], name)) at = (at + 1) & (r->file_cap - 1);
    return &r->file_slots[at];
}

static uint32_t file_number(CrReader *r, StrView name) {
    if (r->files.count * 2 >= r->file_cap) {
        r->file_cap = r->file_cap ? r->file_cap * 2 : 64;
        r->file_slots = ONE_NEW_N(r->arena, uint32_t, r->file_cap);
        for (uint32_t i = 0; i < r->files.count; i++) *file_slot(r, r->files.items[i]) = i + 1;
    }
    uint32_t *slot = file_slot(r, name);
    if (!*slot) {
        *ONE_PUSH(r->arena, &r->files) = name;
        *slot = r->files.count;
    }
    return *slot - 1;
}

static const char *lex(const char *p, const char *end, Tok *t);
static CrValue literal(StrView s);
static bool is_real(const CrValue *v);

static void pop_pack(CrReader *r, StrView label) {
    uint32_t i = r->packs.count;
    while (i && label.len && !sv_eq(r->packs.items[i - 1].label, label)) i--;
    if (!i) return;                                              /* nothing was pushed, or not with this label */
    r->pack = r->packs.items[i - 1].pack;
    r->packs.count = i - 1;
}

/* `(2)`, `()`, `(push)`, `(push, label, 2)`, `(pop, label)`, `(pop, 2)`. A number that is no alignment makes the whole line void. */
static void note_pack(CrReader *r, StrView s) {
    const char *p = s.ptr, *end = s.ptr + s.len;
    Tok t, words[3] = {{0}};
    uint32_t count = 0;
    p = lex(p, end, &t);
    bool odd = !cp_is(&t, "(");
    for (p = lex(p, end, &t); t.kind && !cp_is(&t, ")") && !odd; p = lex(p, end, &t)) {
        if (cp_is(&t, ",")) continue;
        if (count == 3) odd = true;
        else words[count++] = t;
    }
    const bool push = cp_is(&words[0], "push"), pop = cp_is(&words[0], "pop");
    if (cp_is(&words[0], "show") && count == 1) return;
    StrView label = sv_empty();
    uint32_t at = push || pop, number = 0;
    if (at && count > at && words[at].kind == 'i') label = words[at++].s;
    const bool sets = at < count;
    if (sets) {
        const CrValue v = literal(words[at++].s);
        odd |= !v.known || is_real(&v);
        if (!odd && (v.bits > 16 || (v.bits & (v.bits - 1)))) return;
        number = (uint32_t)v.bits;
    }
    if (push) *ONE_PUSH(r->arena, &r->packs) = (PackSlot){label, r->pack};
    if (pop) pop_pack(r, label);
    if (sets || !(push || pop)) r->pack = number;
    if (odd || at < count) r->pack = PACK_ODD;
}

/* The one that is in force at a place of the text. */
static uint32_t pack_at(const CrReader *r, const char *place) {
    uint32_t low = 0, high = r->pack_changes.count;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        if (r->pack_changes.items[middle].from <= place) low = middle + 1;
        else high = middle;
    }
    return low ? r->pack_changes.items[low - 1].pack : 0;
}

static bool starts(StrView s, const char *with, StrView *rest) {
    const size_t n = strlen(with);
    if (s.len < n || memcmp(s.ptr, with, n) != 0) return false;
    *rest = sv_make(s.ptr + n, s.len - (uint32_t)n);
    return true;
}

static void note_redefine_extname(CrReader *r, StrView rest, const char *from) {
    const char *p = rest.ptr, *end = rest.ptr + rest.len;
    while (p < end && isspace((unsigned char)*p)) p++;
    const char *old_start = p;
    while (p < end && is_word(*p)) p++;
    const StrView old_name = sv_make(old_start, (uint32_t)(p - old_start));
    while (p < end && isspace((unsigned char)*p)) p++;
    const char *new_start = p;
    while (p < end && is_word(*p)) p++;
    const uint32_t new_len = (uint32_t)(p - new_start);
    if (!old_name.len || !new_len) return;
    if (r->extnames.count * 2 >= r->extname_cap) {
        r->extname_cap = r->extname_cap ? r->extname_cap * 2 : 64;
        r->extname_buckets = ONE_NEW_N(r->arena, uint32_t, r->extname_cap);
        for (uint32_t i = 0; i < r->extnames.count; i++) {
            uint32_t *b = &r->extname_buckets[sv_hash(r->extnames.items[i].name) & (r->extname_cap - 1)];
            r->extnames.items[i].next = *b;
            *b = i + 1;
        }
    }
    const char *sym = new_start[0] == '_' && new_len > 1
        ? one_printf(r->arena, "%.*s", (int)(new_len - 1), new_start + 1)
        : one_printf(r->arena, "%.*s", (int)new_len, new_start);
    uint32_t *b = &r->extname_buckets[sv_hash(old_name) & (r->extname_cap - 1)];
    *ONE_PUSH(r->arena, &r->extnames) = (ExtnameEntry){.name = old_name, .from = from, .symbol = sym, .next = *b};
    *b = r->extnames.count;
}

static const char *find_extname(const CrReader *r, StrView name, const char *at) {
    if (!r->extname_cap) return NULL;
    for (uint32_t i = r->extname_buckets[sv_hash(name) & (r->extname_cap - 1)]; i; i = r->extnames.items[i - 1].next) {
        const ExtnameEntry *e = &r->extnames.items[i - 1];
        if (e->from <= at && sv_eq(e->name, name)) return e->symbol;
    }
    return NULL;
}

static void note_line(CrReader *r, StrView line) {
    StrView rest;
    if (starts(line, "# 1 \"", &rest)) {
        if (rest.len) r->file = file_number(r, sv_make(rest.ptr, rest.len - 1));
    } else if (starts(line, "#pragma redefine_extname ", &rest)) {
        note_redefine_extname(r, rest, line.ptr);
    } else if (starts(line, "#pragma pack", &rest)) {
        note_pack(r, rest);
        *ONE_PUSH(r->arena, &r->pack_changes) = (PackChange){line.ptr, r->pack};
    } else if (starts(line, "#pragma options", &rest) || starts(line, "#pragma align", &rest)) {
        r->pack = PACK_ODD;                                      /* `options align=mac68k`: another way to lay out */
        *ONE_PUSH(r->arena, &r->pack_changes) = (PackChange){line.ptr, r->pack};
    } else if (starts(line, "#pragma clang assume_nonnull ", &rest)) {
        r->nonnull = rest.len && rest.ptr[0] == 'b';
    } else if (starts(line, "#pragma clang arc_cf_code_audited ", &rest)) {
        r->audited = rest.len && rest.ptr[0] == 'b';
    } else if (starts(line, "#pragma STDC F", &rest) || starts(line, "#pragma clang fp ", &rest) ||
               starts(line, "#pragma float_control", &rest) || starts(line, "#pragma fp_contract", &rest)) {
        bool apart = r->fp == CR_FP_APART;
        if (r->fp != CR_FP_OTHER)
            r->fp = c_fp_pragma(sv_make(line.ptr + 8, line.len - 8), &apart) ? (apart ? CR_FP_APART : CR_FP_FUSED) : CR_FP_OTHER;
    }
}

/* `r`: takes note of the lines with `#`; may be NULL. */
static const char *skip_space(CrReader *r, const char *p, const char *end) {
    for (const char *from = p; p < end; p++) {
        if (*p == '#' && p > from && p[-1] == '\n') {
            const char *line = p, *nl = memchr(p, '\n', (size_t)(end - p));
            p = nl ? nl : end;
            if (r) note_line(r, sv_make(line, (uint32_t)(p - line)));
            if (p == end) break;
        } else if (!isspace((unsigned char)*p)) {
            break;
        }
    }
    return p;
}

static size_t operator_length(const char *p, const char *end) {
    static const char *const two[] = {"<<", ">>", "==", "!=", "<=", ">=", "&&", "||"};
    if (end - p >= 3 && !memcmp(p, "...", 3)) return 3;
    for (size_t i = 0; end - p >= 2 && i < sizeof two / sizeof two[0]; i++) if (!memcmp(p, two[i], 2)) return 2;
    return 1;
}

static const char *lex(const char *p, const char *end, Tok *t) {
    p = skip_space(NULL, p, end);
    *t = (Tok){0};
    if (p >= end) return end;
    const char *s = p;
    if (isdigit((unsigned char)*p) || (*p == '.' && p + 1 < end && isdigit((unsigned char)p[1]))) {
        t->kind = 'n';
        while (p < end && (is_word(*p) || *p == '.' || ((*p == '+' || *p == '-') && strchr("eEpP", p[-1])))) {
            /* The sign belongs to an exponent; 0xE+1 is a sum. */
            if ((*p == '+' || *p == '-') && strchr("eE", p[-1]) && p - s > 1 && s[0] == '0' && (s[1] | 32) == 'x') break;
            p++;
        }
    } else if (is_word(*p)) {
        t->kind = 'i';
        while (p < end && is_word(*p)) p++;
    } else if (*p == '"' || *p == '\'') {
        const char q = *p++;
        t->kind = q == '"' ? 's' : 'c';
        while (p < end && *p != q) p += *p == '\\' && p + 1 < end ? 2 : 1;
        if (p < end) p++;
    } else {
        t->kind = 'p';
        p += operator_length(p, end);
    }
    t->s = sv_make(s, (uint32_t)(p - s));
    return p;
}

/* ---- Splitting ---- */

typedef struct SplitTok { Tok t; int depth; } SplitTok;        /* depth of ( [ { around it */
typedef ONE_VEC(SplitTok) SplitToks;

static uint32_t first_name_of(const CrReader *r) {              /* of the declaration that ends here */
    uint32_t i = r->names.count;
    while (i && r->names.items[i - 1].decl == r->decls.count) i--;
    return i;
}

static void add_name(CrReader *r, StrView name, int space, int rank) {
    *ONE_PUSH(r->arena, &r->names) = (NameEntry){name, r->decls.count, 0, (uint8_t)space, (uint8_t)rank};
}

static bool opens_brackets(const SplitTok *t, uint32_t n, uint32_t i) { return i + 1 < n && cp_is(&t[i].t, "[") && cp_is(&t[i + 1].t, "["); }

static uint32_t skip_attributes(const SplitTok *t, uint32_t n, uint32_t i) {
    for (bool brackets; i < n && ((brackets = opens_brackets(t, n, i)) || cp_is(&t[i].t, "__attribute__") || cp_is(&t[i].t, "__attribute"));) {
        const int depth = t[i++].depth;
        while (i < n && !(t[i].depth == depth && cp_is(&t[i].t, brackets ? "]" : ")"))) i++;
        i++;
    }
    return i;
}

/* `struct X {`, `enum X : int {`, `union X`. Returns where the names of an enum's constants stand, 0: nowhere. */
static uint32_t split_tag(CrReader *r, const SplitTok *t, uint32_t n, uint32_t i) {
    const uint32_t at = skip_attributes(t, n, i + 1);
    const bool named = at < n && t[at].t.kind == 'i';
    uint32_t k = at + named;
    const bool is_enum = cp_is(&t[i].t, "enum");
    k = skip_attributes(t, n, k);
    if (is_enum && k < n && cp_is(&t[k].t, ":")) while (k < n && !cp_is(&t[k].t, "{") && !cp_is(&t[k].t, ";")) k++;
    const bool body = k < n && cp_is(&t[k].t, "{");
    if (named) add_name(r, t[at].t.s, TAG, body ? 2 : 1);
    return is_enum && body ? k + 1 : 0;
}

/* `typedef int (*name)(...)`, `int (*name)(...)`: the name in parentheses behind a star. `int (name)(...)`: alone in
 * them, unless the name of a function is `found`, whose only parameter it then is. */
static bool names_pointer(const SplitTok *t, uint32_t i, bool found) {
    if (t[i].depth != 1) return false;
    uint32_t j = i;
    while (j > 0 && t[j - 1].depth == t[i].depth) {
        if (t[j - 1].t.kind == 'i') { j--; continue; }
        /* A qualifier between the star and the name can have arguments.
         * Skip only complete attributes, never an arbitrary parameter list. */
        if (!cp_is(&t[j - 1].t, ")") && !cp_is(&t[j - 1].t, "]")) break;
        uint32_t start = j - 1;
        while (start && t[start - 1].depth > t[i].depth) --start;
        if (!start) break;
        --start;
        if (start && cp_is(&t[start].t, "(")) --start;
        if (skip_attributes(t, j, start) != j) break;
        j = start;
    }
    if (j < 2) return false;
    if (cp_is(&t[j - 1].t, "*") || cp_is(&t[j - 1].t, "^")) return true;
    const Tok *front = &t[j - 2].t;
    const bool operand = cp_is(front, "__typeof__") || cp_is(front, "__typeof") || cp_is(front, "typeof") || cp_is(front, "_Alignas");
    return !found && j == i && cp_is(&t[j - 1].t, "(") && !operand;
}

/* Words in front of the type of a declaration. */
static bool is_leading_word(const Tok *t) {
    static const char *const words[] = {"static", "extern", "typedef", "inline", "__inline", "__inline__", "const", "__const", "volatile",
                                        "__volatile__", "register", "_Noreturn", "__extension__", "__thread", "_Thread_local"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) if (cp_is(t, words[i])) return true;
    return false;
}

static void index_names(CrReader *r, const SplitToks *toks, bool has_body) {
    const SplitTok *t = toks->items;
    const uint32_t n = toks->count;
    uint32_t constants = 0;                        /* the next one may stand here */
    int enum_depth = 0;
    bool found = false;                            /* parameters and bodies come after the name of a function */
    bool typed = false;                            /* the first word is a type, also in front of a parenthesis */
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].t.kind == 'p' && cp_is(&t[i].t, "}") && t[i].depth < enum_depth) constants = 0;
        if (t[i].t.kind == 'p' && cp_is(&t[i].t, ",") && constants && t[i].depth == enum_depth) constants = i + 1;
        if (opens_brackets(t, n, i)) { i = skip_attributes(t, n, i) - 1; continue; }
        if (t[i].t.kind != 'i') continue;
        if (cp_is(&t[i].t, "struct") || cp_is(&t[i].t, "union") || cp_is(&t[i].t, "enum")) {
            const uint32_t at = split_tag(r, t, n, i);
            if (at) { constants = at; enum_depth = t[at - 1].depth + 1; }
            const uint32_t name = skip_attributes(t, n, i + 1);
            i = name < n && t[name].t.kind == 'i' ? name : i;
            typed = true;
            continue;
        }
        if (constants && i == constants) { add_name(r, t[i].t.s, ORDINARY, 2); continue; }
        if (cp_is(&t[i].t, "__attribute__") || cp_is(&t[i].t, "__attribute")) { i = skip_attributes(t, n, i) - 1; continue; }
        if (cp_is(&t[i].t, "__asm") || cp_is(&t[i].t, "__asm__") || cp_is(&t[i].t, "__typeof__")) continue;
        if (!typed) { typed = !is_leading_word(&t[i].t); continue; }
        const uint32_t behind = skip_attributes(t, n, i + 1);
        if (behind >= n) continue;
        const Tok *next = &t[behind].t;
        const bool ends = cp_is(next, "(") || cp_is(next, "[") || cp_is(next, ",") || cp_is(next, ";") || cp_is(next, "=") ||
                          cp_is(next, "__asm") || cp_is(next, "__asm__");
        if (t[i].depth == 0 && ends && !(found && has_body)) {
            add_name(r, t[i].t.s, ORDINARY, has_body ? 2 : 1);
            found = true;
        } else if (cp_is(next, ")") || cp_is(next, "(") || cp_is(next, "[")) {
            if (!names_pointer(t, i, found)) continue;
            add_name(r, t[i].t.s, ORDINARY, has_body ? 2 : 1);
            found = true;
        }
    }
}

/* The next token; takes note of the lines with `#` in front of it. */
static const char *split_lex(CrReader *r, const char *p, const char *end, Tok *t) { return lex(skip_space(r, p, end), end, t); }

/* `as`: what holds where the declaration begins. */
static void end_decl(CrReader *r, const SplitToks *toks, CrDecl as, const char *end, bool has_body) {
    if (!as.is_objc) index_names(r, toks, has_body);
    as.text = sv_make(as.text.ptr, (uint32_t)(end - as.text.ptr));
    as.first_name = first_name_of(r);
    as.has_body = has_body;
    as.fp = r->fp;
    *ONE_PUSH(r->arena, &r->decls) = as;
}

/* The names that an Objective-C declaration makes; `t`: what stands behind its first word. The result is the class of a
 * category, which makes no name. */
static StrView index_objc(CrReader *r, const SplitTok *t, uint32_t n, bool interface, bool protocol) {
    uint32_t i = 0;
    int angle = 0;
    if (!n || t[0].t.kind != 'i') return sv_empty();
    if (interface) {                                             /* `@interface A <T> (C)` */
        for (i = 1; i < n && (angle || cp_is(&t[i].t, "<")); i++) angle += cp_angles(&t[i].t);
        if (i < n && cp_is(&t[i].t, "(")) return t[0].t.s;
        add_name(r, t[0].t.s, ORDINARY, 2);
        return sv_empty();
    }
    const bool forward = !protocol || (n > 1 && (cp_is(&t[1].t, ";") || cp_is(&t[1].t, ",")));
    for (; i < n; i++) {
        angle += cp_angles(&t[i].t);
        if (t[i].t.kind == 'i' && !angle) add_name(r, t[i].t.s, protocol ? PROTOCOL : ORDINARY, forward ? 1 : 2);
        if (!forward) break;
    }
    return sv_empty();
}

static const char *split_one(CrReader *r, SplitToks *toks, const char *p, const char *end);

/* Where the members of `@interface A <T> (C) : B <P> { ivars }` or `@protocol A <P>` begin; `i`: its name. */
static uint32_t first_member(const SplitTok *t, uint32_t n, uint32_t i) {
    bool more = true;
    for (i++; more && i < n;) {
        more = false;
        if (cp_is(&t[i].t, "<")) {
            int angle = 0;
            do angle += cp_angles(&t[i++].t); while (angle > 0 && i < n);
            more = true;
        } else if (cp_is(&t[i].t, "(") || cp_is(&t[i].t, "{")) {
            const int depth = t[i++].depth;
            while (i < n && t[i].depth > depth) i++;
            i++;
            more = true;
        } else if (cp_is(&t[i].t, ":")) {
            i += 2;
            more = true;
        }
    }
    return i;
}

/* What C declares between the members of a class holds everywhere, as if it stood behind the class. */
static void split_inside(CrReader *r, const SplitTok *t, uint32_t n, uint32_t i, const char *end) {
    const uint32_t file = r->file;
    const bool nonnull = r->nonnull, audited = r->audited;
    SplitToks own = {0};
    while (i < n) {
        const Tok *word = &t[i].t;
        if (cp_is(word, ";")) i++;
        else if (cp_is(word, "@")) {
            i++;
            if (i < n && (cp_is(&t[i].t, "optional") || cp_is(&t[i].t, "required"))) i++;
            else while (i < n && !(t[i].depth == 0 && cp_is(&t[i].t, ";"))) i++;
        } else if (cp_is(word, "+") || cp_is(word, "-")) {
            while (i < n && !(t[i].depth == 0 && cp_is(&t[i].t, ";"))) i++;
        } else {
            const char *behind = split_one(r, &own, word->s.ptr, end);
            while (i < n && t[i].t.s.ptr < behind) i++;
        }
    }
    r->file = file;
    r->nonnull = nonnull;
    r->audited = audited;
}

/* `@class A, B;`, `@interface ... @end`, `@protocol ... @end`, `@protocol A;`. The names of classes go among the ordinary ones. */
static const char *split_objc(CrReader *r, SplitToks *toks, CrDecl as, const char *p, const char *end) {
    Tok t;
    p = split_lex(r, p, end, &t);
    const bool forward = cp_is(&t, "class"), interface = cp_is(&t, "interface"), protocol = cp_is(&t, "protocol");
    const uint32_t first = toks->count;                          /* attributes may stand in front */
    uint32_t words = 0;
    bool ends_here = !interface && !protocol;
    int depth = 0;
    for (p = split_lex(r, p, end, &t); t.kind; p = split_lex(r, p, end, &t)) {
        depth -= cp_is(&t, ")") || cp_is(&t, "]") || cp_is(&t, "}");
        *ONE_PUSH(r->arena, toks) = (SplitTok){t, depth};
        depth += cp_is(&t, "(") || cp_is(&t, "[") || cp_is(&t, "{");
        words += t.kind == 'i';
        if (protocol && words == 1 && (cp_is(&t, ";") || cp_is(&t, ","))) ends_here = true;
        if (ends_here && cp_is(&t, ";")) break;
        if (!ends_here && cp_is(&t, "@")) {
            p = split_lex(r, p, end, &t);
            if (cp_is(&t, "end")) break;
            *ONE_PUSH(r->arena, toks) = (SplitTok){t, depth};
        }
    }
    if (forward || interface || protocol) as.category_of = index_objc(r, toks->items + first, toks->count - first, interface, protocol);
    as.is_objc = true;
    end_decl(r, NULL, as, p, false);
    if (!ends_here) split_inside(r, toks->items, toks->count, first_member(toks->items, toks->count, first), p);
    return p;
}

/* Reads one declaration at top level; returns the place behind it. */
static const char *split_one(CrReader *r, SplitToks *toks, const char *p, const char *end) {
    int depth = 0;
    bool tag = false, after_colon = false, body = false, value = false;
    CrFloat outer_fp = r->fp;
    int tag_names = 0;
    const CrDecl as = {.text = sv_make(p, 0), .file = r->file, .nonnull = r->nonnull, .audited = r->audited};
    toks->count = 0;
    for (;;) {
        Tok t;
        const char *next = split_lex(r, p, end, &t);
        if (!t.kind) {
            if (toks->count) end_decl(r, toks, as, next, false);
            return next;
        }
        if (depth == 0 && !value && cp_is(&t, "@")) return split_objc(r, toks, as, next, end);
        const bool open = cp_is(&t, "(") || cp_is(&t, "[") || cp_is(&t, "{"), close = cp_is(&t, ")") || cp_is(&t, "]") || cp_is(&t, "}");
        if (depth == 0) {
            if (cp_is(&t, "struct") || cp_is(&t, "union") || cp_is(&t, "enum")) { tag = true; tag_names = 0; after_colon = false; }
            else if (cp_is(&t, "=")) value = true;
            else if (cp_is(&t, "{")) {
                body = !tag && !value;
                outer_fp = r->fp;
            } else if (cp_is(&t, ":")) after_colon = true;
            else if (cp_is(&t, "*")) tag = false;
            else if (t.kind == 'i' && !after_colon && !cp_is(&t, "__attribute__") && ++tag_names > 1) tag = false;
        }
        depth -= close;
        *ONE_PUSH(r->arena, toks) = (SplitTok){t, depth};
        depth += open;
        p = next;
        if (depth < 0) depth = 0;
        if (depth) continue;
        if (cp_is(&t, ";") || (body && cp_is(&t, "}"))) {
            /* The body parser applies local directives to the inherited mode. */
            if (body) r->fp = outer_fp;
            if (toks->count > 1) end_decl(r, toks, as, next, body);
            return next;
        }
        if (cp_is(&t, "}")) tag = false;
    }
}

static uint32_t hash_name(StrView name, int space) { return (sv_hash(name) + (uint32_t)space) * 2654435761u; }

static void index_all(CrReader *r) {
    r->bucket_count = 16;
    while (r->bucket_count < r->names.count) r->bucket_count *= 2;
    r->buckets = ONE_NEW_N(r->arena, uint32_t, r->bucket_count);
    for (uint32_t i = r->names.count; i-- > 0;) {
        NameEntry *e = &r->names.items[i];
        uint32_t *b = &r->buckets[hash_name(e->name, e->space) & (r->bucket_count - 1)];
        e->next = *b;
        *b = i + 1;
    }
    r->macro_cap = 16;
    while (r->macro_cap < r->text->macro_count * 2) r->macro_cap *= 2;
    r->macro_slots = ONE_NEW_N(r->arena, uint32_t, r->macro_cap);
    for (uint32_t i = 0; i < r->text->macro_count; i++) {
        uint32_t at = hash_name(sv_from_cstr(r->text->macros[i].name), ORDINARY) & (r->macro_cap - 1);
        while (r->macro_slots[at]) at = (at + 1) & (r->macro_cap - 1);
        r->macro_slots[at] = i + 1;
    }
}

CrReader *cr_open(Arena *arena, const ClangText *text, const char *platform) {
    CrReader *r = ONE_NEW(arena, CrReader);
    r->arena = arena;
    r->text = text;
    r->platform = platform;
    SplitToks toks = {0};
    const char *p = text->text.ptr, *end = p + text->text.len;
    (void)file_number(r, sv_from_cstr("-"));
    while (p < end) {                              /* the text starts with a line end */
        p = skip_space(r, p, end);
        if (p < end) p = split_one(r, &toks, p, end);
    }
    index_all(r);
    return r;
}

uint32_t cr_count(const CrReader *r) { return r->decls.count; }
void cr_set_arena(CrReader *r, Arena *arena) { if (r) r->arena = arena; }
uint32_t cr_in_file(const CrReader *r, uint32_t i) { return r->decls.items[i].file; }

bool cr_category(const CrReader *r, uint32_t i, StrView *class) {
    *class = r->decls.items[i].category_of;
    return class->len != 0;
}

bool cr_name_in(const CrReader *r, uint32_t i, uint32_t k, StrView *name) {
    const uint32_t at = r->decls.items[i].first_name + k;
    if (at >= r->names.count || r->names.items[at].decl != i) return false;
    *name = r->names.items[at].name;
    return true;
}
StrView cr_file(const CrReader *r, uint32_t file) { return r->files.items[file]; }
uint32_t cr_file_count(const CrReader *r) { return r->files.count; }
uint32_t cr_file_named(const CrReader *r, StrView name) { return *file_slot(r, name) - 1; }

static CrDecl *find_decl(const CrReader *r, StrView name, int space) {
    const NameEntry *best = NULL;
    for (uint32_t i = r->buckets[hash_name(name, space) & (r->bucket_count - 1)]; i; i = r->names.items[i - 1].next) {
        const NameEntry *e = &r->names.items[i - 1];
        if (e->space == space && sv_eq(e->name, name) && (!best || e->rank > best->rank)) best = e;
    }
    return best ? &r->decls.items[best->decl] : NULL;
}

const CrDecl *cr_find(const CrReader *r, StrView name, bool tag) { return find_decl(r, name, tag ? TAG : ORDINARY); }

const CrDecl *cr_find_protocol(const CrReader *r, StrView name) { return find_decl(r, name, PROTOCOL); }

bool cr_pack(const CrReader *r, const CrDecl *d, uint32_t *pack) {
    *pack = pack_at(r, d->text.ptr);
    return *pack != PACK_ODD;
}


static const ClangMacro *find_macro(const CrReader *r, StrView name) {
    for (uint32_t at = hash_name(name, ORDINARY) & (r->macro_cap - 1); r->macro_slots[at]; at = (at + 1) & (r->macro_cap - 1)) {
        const ClangMacro *m = &r->text->macros[r->macro_slots[at] - 1];
        if (sv_eq_cstr(name, m->name)) return m;
    }
    return NULL;
}

/* ---- Types ---- */

CrType *cp_new_type(CrReader *r, CrKind kind) {
    CrType *t = ONE_NEW(r->arena, CrType);
    t->kind = kind;
    return t;
}

static CrType *bad(CrReader *r, const char *why) {
    CrType *t = cp_new_type(r, CR_BAD);
    t->why = why;
    return t;
}

static CrType *number(CrReader *r, CrNumber n) {
    CrType *t = cp_new_type(r, n >= CR_HALF ? CR_FLOATING : CR_INTEGER);
    t->number = n;
    return t;
}

const CrType *cr_plain(const CrType *t) {
    while (t->kind == CR_ALIAS) t = t->to;
    return t;
}

bool cr_is_signed(CrNumber n) {
    return n == CR_CHAR || n == CR_SCHAR || n == CR_SHORT || n == CR_INT || n == CR_LONG || n == CR_LLONG;
}

static uint32_t number_size(CrNumber n) {
    static const uint8_t size[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 8, 8, 2, 4, 8, 8};
    return size[n];
}

Arena *cp_arena(const CrReader *r) { return r->arena; }

/* The record or enum of a tag, made at the first mention. */
static uint32_t *tag_slot(CrReader *r, StrView tag, bool is_enum) {
    if ((r->records.count + r->enums.count) * 2 >= r->tag_cap) {
        const uint32_t cap = r->tag_cap ? r->tag_cap * 2 : 64, *old = r->tag_slots, old_cap = r->tag_cap;
        r->tag_slots = ONE_NEW_N(r->arena, uint32_t, cap);
        r->tag_cap = cap;
        for (uint32_t i = 0; i < old_cap; i++) {
            if (!old[i]) continue;
            const uint32_t index = (old[i] >> 1) - 1;
            *tag_slot(r, old[i] & 1 ? r->enums.items[index]->tag : r->records.items[index]->tag, old[i] & 1) = old[i];
        }
    }
    uint32_t at = hash_name(tag, is_enum) & (r->tag_cap - 1);
    for (; r->tag_slots[at]; at = (at + 1) & (r->tag_cap - 1)) {
        const uint32_t v = r->tag_slots[at], index = (v >> 1) - 1;
        if ((v & 1) != is_enum) continue;
        if (sv_eq(tag, is_enum ? r->enums.items[index]->tag : r->records.items[index]->tag)) break;
    }
    return &r->tag_slots[at];
}

static CrRecord *record_of(CrReader *r, StrView tag, bool is_union) {
    if (!tag.len) {
        CrRecord *fresh = ONE_NEW(r->arena, CrRecord);
        fresh->is_union = is_union;
        return fresh;
    }
    uint32_t *slot = tag_slot(r, tag, false);
    if (*slot) return r->records.items[(*slot >> 1) - 1];
    CrRecord *fresh = ONE_NEW(r->arena, CrRecord);
    fresh->tag = tag;
    fresh->is_union = is_union;
    *ONE_PUSH(r->arena, &r->records) = fresh;
    *slot = r->records.count << 1;
    return fresh;
}

static CrEnum *enum_of(CrReader *r, StrView tag) {
    uint32_t *slot = tag.len ? tag_slot(r, tag, true) : NULL;
    if (slot && *slot) return r->enums.items[(*slot >> 1) - 1];
    CrEnum *fresh = ONE_NEW(r->arena, CrEnum);
    fresh->tag = tag;
    if (!slot) return fresh;
    *ONE_PUSH(r->arena, &r->enums) = fresh;
    *slot = r->enums.count << 1 | 1;
    return fresh;
}

/* ---- Layout ---- */

static uint64_t round_up(uint64_t v, uint64_t to) { return (v + to - 1) / to * to; }

static bool lay_out_fields(CrReader *r, CrRecord *rec) {
    uint64_t bits = 0;
    uint32_t most = 1;
    if (rec->pack == PACK_ODD) return false;
    for (uint32_t i = 0; i < rec->field_count; i++) {
        CrField *f = &rec->fields[i];
        uint64_t size;
        uint32_t align;
        if (cr_plain(f->type)->kind == CR_ARRAY && cr_plain(f->type)->no_count) {
            if (!cr_layout(r, cr_plain(f->type)->to, &size, &align)) return false;
            size = 0;
        } else if (!cr_layout(r, f->type, &size, &align)) {
            return false;
        }
        const bool packed = rec->attrs.packed || f->attrs.packed;
        uint32_t at = packed ? 1 : align;
        if (f->attrs.aligned > at) at = f->attrs.aligned;
        if (rec->pack && at > rec->pack) at = rec->pack;
        uint64_t start = rec->is_union ? 0 : bits, width = size * 8;
        if (f->is_bits) {
            if (packed || rec->pack || f->attrs.aligned || align != size) return false;          /* not measured */
            if (!f->bits || start % width + f->bits > width) start = round_up(start, (uint64_t)align * 8);
            width = f->bits;
            if (!f->name.len) at = 1;
        } else {
            start = round_up(start, (uint64_t)at * 8);
        }
        f->offset = start;
        if (start + width > bits) bits = start + width;
        if (at > most) most = at;
    }
    if (rec->attrs.aligned > most) most = rec->attrs.aligned;
    rec->align = most;
    rec->size = round_up((bits + 7) / 8, most);
    return true;
}

static bool lay_out(CrReader *r, CrRecord *rec) {
    if (rec->laid_out) return !rec->why;
    if (rec->busy || !cr_complete(r, rec)) return false;
    rec->busy = true;
    if (!lay_out_fields(r, rec)) rec->why = "the layout of a field is not known";
    rec->busy = false;
    rec->laid_out = true;
    return !rec->why;
}

bool cr_layout(CrReader *r, const CrType *t, uint64_t *size, uint32_t *align) {
    uint32_t own = 0;
    bool is_atomic = t->is_atomic;
    /* An alias may also lower the alignment, and the outermost one that says something decides. */
    for (; t->kind == CR_ALIAS; t = t->to) { if (!own) own = t->alias->attrs.aligned; is_atomic |= t->is_atomic; }
    switch (t->kind) {
        case CR_BOOL: *size = *align = 1; break;
        case CR_INTEGER: case CR_FLOATING: *align = number_size(t->number); *size = *align; break;
        case CR_POINTER: case CR_BLOCK: case CR_OBJECT: *size = *align = 8; break;
        case CR_ENUM:
            if (!cr_complete_enum(r, t->tag) && !t->tag->raw) return false;
            return cr_layout(r, t->tag->raw, size, align);
        case CR_ARRAY:
            if (t->no_count || !cr_layout(r, t->to, size, align) || (*size && t->count > UINT32_MAX / *size)) return false;
            *size *= t->count;
            break;
        case CR_RECORD:
            if (!lay_out(r, t->record)) return false;
            *size = t->record->size;
            *align = t->record->align;
            break;
        case CR_VECTOR: {
            if (!cr_layout(r, t->to, size, align) || !*size) return false;
            const uint64_t lanes = t->count == 3 ? 4 : t->count;
            if (lanes > UINT32_MAX / *size) return false;
            *size *= lanes;
            *align = *size < 16 ? (uint32_t)*size : 16;
            break;
        }
        case CR_BAD:
            if (t->count != 16 || (!sv_eq_cstr(t->name, "__int128") && !sv_eq_cstr(t->name, "unsigned __int128"))) return false;
            *size = *align = 16;
            break;
        case CR_VOID: case CR_FUNCTION: case CR_ALIAS: return false;
    }
    if (is_atomic) {
        if (*size == 1 || *size == 2 || *size == 4 || *size == 8 || *size == 16) {
            if (*align < (uint32_t)*size) *align = (uint32_t)*size;
        } else {
            return false;
        }
    }
    if (own) *align = own;
    return true;
}

/* ---- The parser of one declaration ---- */

void cp_fail(Parse *p, const char *why) { if (!p->why) p->why = why; }

bool cp_accept(Parse *p, const char *s) {
    if (!cp_is(&p->t[p->at], s)) return false;
    p->at++;
    return true;
}

void cp_expect(Parse *p, const char *s) {
    if (!cp_accept(p, s)) cp_fail(p, one_printf(p->r->arena, "`%s` is missing", s));
}

/* Of `A<id<P>>` the last two are one token of C. */
void cp_close_angle(Parse *p) {
    if (!cp_is(&p->t[p->at], ">>")) { cp_expect(p, ">"); return; }
    if (p->in_angles) p->at++;
    p->in_angles = !p->in_angles;
}

int cp_angles(const Tok *t) { return cp_is(t, "<") - cp_is(t, ">") - 2 * cp_is(t, ">>"); }

/* Behind the bracket that belongs to the one at `at`. */
uint32_t cp_matching(const Tok *t, uint32_t at) {
    int depth = 0;
    for (; t[at].kind; at++) {
        if (cp_is(&t[at], "(") || cp_is(&t[at], "[") || cp_is(&t[at], "{")) depth++;
        else if ((cp_is(&t[at], ")") || cp_is(&t[at], "]") || cp_is(&t[at], "}")) && --depth == 0) return at + 1;
    }
    return at;
}

static CrValue expression(Parse *p, int least);

const char *cp_string_in(CrReader *r, const Tok *t) {
    return t->kind == 's' ? one_printf(r->arena, "%.*s", (int)t->s.len - 2, t->s.ptr + 1) : NULL;
}

/* Those that say nothing about how Swift sees the declaration or how it is called. */
static bool is_harmless(StrView n) {
    static const char *const known[] = {
        "deprecated", "visibility", "used", "unused", "always_inline", "noinline", "nodebug", "format", "format_arg", "const",
        "pure", "nothrow", "warn_unused_result", "cold", "hot", "malloc", "alloc_size", "alloc_align", "may_alias",
        "no_sanitize", "no_sanitize_address", "no_sanitize_thread", "not_tail_called", "disable_tail_calls", "sentinel",
        "diagnose_if", "gnu_inline", "artificial", "leaf", "no_instrument_function",
        "deprecated_msg", "external_source_symbol", "section", "assume_aligned", "objc_requires_super", "swift_attr_none",
        "ns_returns_inner_pointer", "ns_returns_autoreleased", "exclude_from_explicit_instantiation", "no_stack_protector",
        "bounds_safety_ignored", "iboutlet", "ibaction", "objc_boxable", "swift_async_none", "constructor", "destructor",
        "nodiscard", "maybe_unused", "objc_root_class", "objc_exception", "objc_independent_class", "NSObject", "objc_protocol_requires_explicit_implementation"};
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) if (sv_eq_cstr(n, known[i])) return true;
    return false;
}

/* Whoever uses the type has to know. */
static bool changes_type(StrView n) {
    static const char *const known[] = {"vector_size", "neon_vector_type", "neon_polyvector_type", "mode",
                                        "address_space", "matrix_type"};
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) if (sv_eq_cstr(n, known[i])) return true;
    return false;
}

static void nonnull_arguments(Parse *p, CrAttrs *a, uint32_t from, uint32_t to) {
    a->all_nonnull |= from >= to;
    for (uint32_t i = from; i < to; i++) {
        if (p->t[i].kind != 'n') continue;
        const uint32_t n = (uint32_t)strtoul(p->t[i].s.ptr, NULL, 0);
        if (n && n <= 64) a->nonnull |= UINT64_C(1) << (n - 1);
        else a->odd = "`nonnull` for a parameter behind the 64th";
    }
}

/* "10.2", "10_2" and "10" as major << 16 | minor << 8 | patch. */
static uint32_t version(StrView s) {
    uint32_t parts[3] = {0};
    for (uint32_t i = 0, k = 0; i < s.len && k < 3; i++) {
        if (isdigit((unsigned char)s.ptr[i])) parts[k] = parts[k] * 10 + (uint32_t)(s.ptr[i] - '0');
        else k++;
    }
    return parts[0] << 16 | parts[1] << 8 | parts[2];
}

/* `availability(ios, introduced=8.0, deprecated=7.0)`. What was old when Swift came is not there for Swift. */
static void availability(Parse *p, CrAttrs *a, uint32_t from, uint32_t to) {
    const Tok *who = &p->t[from];
    const bool swift = cp_is(who, "swift"), mac = !strcmp(p->r->platform, "macos");
    const uint32_t old = mac ? 10u << 16 | 10u << 8 : 8u << 16;
    if (!cp_is(who, p->r->platform) && !(mac && cp_is(who, "macosx")) && !cp_is(who, "anyAppleOS") && !swift) return;
    for (uint32_t i = from; i < to; i++) {
        const uint32_t v = i + 2 < to && cp_is(&p->t[i + 1], "=") ? version(p->t[i + 2].s) : 0;
        if (cp_is(&p->t[i], "unavailable") || cp_is(&p->t[i], "obsoleted")) a->unavailable = true;
        if (!swift && cp_is(&p->t[i], "deprecated") && v && v < old) a->unavailable = true;
        if (!swift && cp_is(&p->t[i], "introduced") && v > a->introduced) a->introduced = v;
    }
}

/* An attribute of Swift in a string. */
static void swift_attribute(CrAttrs *a, const char *text) {
    static const char checked_only[] = "@_unavailableFromAsync";
    static const char *const sendable[] = {"@Sendable", "@unchecked Sendable", "@_nonSendable", "@_nonSendable(_assumed)"};
    if (!text) { a->odd = "an empty `swift_attr`"; return; }
    if (!strncmp(text, checked_only, sizeof checked_only - 1)) return;
    for (size_t i = 0; i < sizeof sendable / sizeof sendable[0]; i++) {
        if (!strcmp(text, sendable[i])) { a->sendable = i < 2 ? CR_SENDABLE : CR_NOT_SENDABLE; return; }
    }
    if (!strcmp(text, "@MainActor") || !strcmp(text, "@UIActor")) { a->actor = "MainActor"; return; }
    if (!strcmp(text, "nonisolated")) { a->nonisolated = true; return; }
    a->odd = "the attribute `swift_attr`";
}

static void aligned(Parse *p, CrAttrs *a, uint32_t from, uint32_t to) {
    uint32_t align = 16;
    if (from < to) {
        const uint32_t back = p->at;
        p->at = from;
        const CrValue v = expression(p, 0);
        align = (uint32_t)v.bits;
        if (!v.known || p->at != to || !align || (align & (align - 1))) cp_fail(p, "an alignment that is not understood");
        p->at = back;
    }
    if (align > a->aligned) a->aligned = align;
}

static bool valid_vector_lanes(uint64_t n) {
    return n == 2 || n == 3 || n == 4 || n == 8 || n == 16 || n == 32 || n == 64;
}

static void ext_vector_type(Parse *p, CrAttrs *a, uint32_t from, uint32_t to) {
    if (from >= to) { cp_fail(p, "a vector lane count that is not understood"); return; }
    const uint32_t back = p->at;
    p->at = from;
    const CrValue v = expression(p, 0);
    if (!v.known || p->at != to || v.type >= CR_HALF || (cr_is_signed(v.type) && (int64_t)v.bits < 0) || !valid_vector_lanes(v.bits)) {
        cp_fail(p, "a vector lane count that is not supported");
    } else if (a->vector_lanes && a->vector_lanes != (uint32_t)v.bits) {
        cp_fail(p, "conflicting `ext_vector_type` attributes");
    } else {
        a->vector_lanes = (uint32_t)v.bits;
    }
    p->at = back;
}

static const CrType *apply_vector_attr(Parse *p, const CrType *t, CrAttrs *a) {
    const uint32_t lanes = a->vector_lanes;
    a->vector_lanes = 0;
    if (!lanes || p->why) return t;
    const CrType *plain = cr_plain(t);
    if ((plain->kind != CR_INTEGER && plain->kind != CR_FLOATING) || plain->number == CR_LDOUBLE) {
        cp_fail(p, "a vector element type that is not supported");
        return t;
    }
    CrType *vec = cp_new_type(p->r, CR_VECTOR);
    vec->to = t;
    vec->count = lanes;
    vec->is_const = t->is_const;
    vec->is_volatile = t->is_volatile;
    return vec;
}

static CrErrorKind error_kind(const Tok *t) {
    static const char *const kinds[] = {"none", "nonnull_error", "null_result", "zero_result", "nonzero_result"};
    for (int i = 0; i < 5; i++) if (cp_is(t, kinds[i])) return (CrErrorKind)(CR_ERROR_NONE + i);
    return CR_ERROR_NOT_SAID;
}

/* Those of Objective-C. */
static bool objc_attribute(Parse *p, CrAttrs *a, StrView n, uint32_t from, uint32_t to) {
    const Tok *first = &p->t[from];
    if (sv_eq_cstr(n, "swift_bridge")) a->swift_bridge = cp_string_in(p->r, first);
    else if (sv_eq_cstr(n, "objc_runtime_name")) a->runtime_name = cp_string_in(p->r, first);
    else if (sv_eq_cstr(n, "swift_async_name")) a->async_name = cp_string_in(p->r, first);
    else if (sv_eq_cstr(n, "swift_async_error")) {
        if (cp_is(first, "zero_argument")) a->async_error_kind = 1;
        else if (cp_is(first, "nonzero_argument")) a->async_error_kind = 2;
        else if (cp_is(first, "none")) { a->async_error_kind = 0; return true; }
        else { a->async_kind = CR_ASYNC_ODD; return true; }
        a->async_error_arg = 1;
        if (from + 2 < to && cp_is(&p->t[from + 1], ",")) {
            StrView num = p->t[from + 2].s;
            int val = 0;
            for (uint32_t k = 0; k < num.len; k++) {
                if (num.ptr[k] < '0' || num.ptr[k] > '9') { val = -1; break; }
                val = val * 10 + (num.ptr[k] - '0');
            }
            a->async_error_arg = val;
        }
    }
    else if (sv_eq_cstr(n, "swift_async")) a->async_kind = cp_is(first, "none") ? CR_ASYNC_NONE : CR_ASYNC_ODD;
    else if (sv_eq_cstr(n, "swift_error")) a->error_kind = error_kind(first);
    else if (sv_eq_cstr(n, "objc_designated_initializer")) a->designated = true;
    else if (sv_eq_cstr(n, "objc_subclassing_restricted")) a->restricted = true;
    else if (sv_eq_cstr(n, "objc_method_family")) {
        a->family = cp_is(first, "none") ? CR_FAMILY_NONE : cp_is(first, "init") ? CR_FAMILY_INIT : CR_FAMILY_RETAINED;
    } else if (sv_eq_cstr(n, "objc_ownership") && cp_is(first, "autoreleasing")) return true;    /* `NSError *__autoreleasing *` */
    else return false;
    return true;
}

/* One attribute; its arguments are the tokens from `from` to `to`. */
static void attribute(Parse *p, CrAttrs *a, StrView n, uint32_t from, uint32_t to) {
    const Tok *first = &p->t[from];
    const StrView spelling = n;
    if (n.len > 4 && !memcmp(n.ptr, "__", 2) && !memcmp(n.ptr + n.len - 2, "__", 2)) n = sv_make(n.ptr + 2, n.len - 4);
    if (objc_attribute(p, a, n, from, to)) return;
    if (sv_eq_cstr(n, "swift_name")) a->swift_name = cp_string_in(p->r, first);
    else if (sv_eq_cstr(n, "swift_private")) a->swift_private = true;
    else if (sv_eq_cstr(n, "swift_newtype") || sv_eq_cstr(n, "swift_wrapper")) a->newtype = true;
    else if (sv_eq_cstr(n, "enum_extensibility")) *(cp_is(first, "closed") ? &a->closed : &a->open) = true;
    else if (sv_eq_cstr(n, "flag_enum")) a->flags = true;
    else if (sv_eq_cstr(n, "ns_error_domain")) a->error_domain = true;
    else if (sv_eq_cstr(n, "packed")) a->packed = true;
    else if (sv_eq_cstr(n, "aligned")) aligned(p, a, from, to);
    else if (sv_eq_cstr(n, "ext_vector_type")) ext_vector_type(p, a, from, to);
    else if (sv_eq_cstr(n, "unavailable") || sv_eq_cstr(n, "returns_twice")) a->unavailable = true;
    else if (sv_eq_cstr(n, "availability")) availability(p, a, from, to);
    else if (sv_eq_cstr(n, "swift_attr")) swift_attribute(a, cp_string_in(p->r, first));
    else if (sv_eq_cstr(n, "noreturn") || sv_eq_cstr(n, "analyzer_noreturn")) a->noreturn |= n.len == 8;
    else if (sv_eq_cstr(n, "noescape")) a->noescape = true;
    else if (sv_eq_cstr(n, "returns_nonnull")) a->returns_nonnull = true;
    else if (sv_eq_cstr(n, "nonnull")) nonnull_arguments(p, a, from, to);
    else if (sv_eq_cstr(n, "cf_returns_retained") || sv_eq_cstr(n, "ns_returns_retained")) a->retained = true;
    else if (sv_eq_cstr(n, "cf_returns_not_retained") || sv_eq_cstr(n, "ns_returns_not_retained")) a->not_retained = true;
    else if (sv_eq_cstr(n, "objc_bridge") || sv_eq_cstr(n, "objc_bridge_mutable")) a->bridged = true;
    else if (sv_eq_cstr(n, "weak") || sv_eq_cstr(n, "weak_import")) a->weak = true;
    else if (sv_eq_cstr(n, "swiftcall")) a->swiftcall = true;
    else if (sv_eq_cstr(n, "overloadable") && !a->overloadable.len) a->overloadable = spelling;
    else if (sv_eq_cstr(n, "enable_if")) a->enable_if = true;
    else if (changes_type(n)) cp_fail(p, one_printf(p->r->arena, "the attribute `%.*s`", (int)n.len, n.ptr));
    else if (!is_harmless(n)) a->odd = one_printf(p->r->arena, "the attribute `%.*s`", (int)n.len, n.ptr);
}

static void attribute_list(Parse *p, CrAttrs *a, bool brackets) {     /* behind __attribute__, or `[[...]]` */
    const uint32_t end = cp_matching(p->t, p->at);
    p->at += 2;                                                 /* (( */
    while (p->at < end && !cp_is(&p->t[p->at], brackets ? "]" : ")")) {
        if (cp_accept(p, ",")) continue;
        StrView name = p->t[p->at++].s;
        if (brackets && cp_is(&p->t[p->at], ":") && cp_is(&p->t[p->at + 1], ":")) {
            if (!sv_eq_cstr(name, "clang") && !sv_eq_cstr(name, "gnu") && !sv_eq_cstr(name, "__gnu__") && !sv_eq_cstr(name, "_Clang"))
                a->odd = one_printf(p->r->arena, "an attribute of `%.*s`", (int)name.len, name.ptr);
            p->at += 2;
            name = p->t[p->at++].s;
        }
        uint32_t from = p->at, to = p->at;
        if (cp_is(&p->t[p->at], "(")) {
            const uint32_t behind = cp_matching(p->t, p->at);
            from = p->at + 1;
            to = behind - 1;
            p->at = behind;
        }
        attribute(p, a, name, from, to);
    }
    p->at = end;
}

static void asm_label(Parse *p, CrAttrs *a) {
    const uint32_t end = cp_matching(p->t, p->at);
    const char *label = "";
    for (uint32_t i = p->at + 1; label && i + 1 < end; i++) {           /* pieces of a string */
        const char *piece = cp_string_in(p->r, &p->t[i]);
        label = piece ? one_printf(p->r->arena, "%s%s", label, piece) : NULL;
    }
    if (!label || label[0] != '_') cp_fail(p, "an `__asm` that is no plain label");
    else a->symbol = label + 1;
    p->at = end;
}

bool cp_attributes(Parse *p, CrAttrs *a) {
    const uint32_t from = p->at;
    for (;;) {
        if (cp_accept(p, "__attribute__") || cp_accept(p, "__attribute")) attribute_list(p, a, false);
        else if (cp_is(&p->t[p->at], "[") && cp_is(&p->t[p->at + 1], "[")) attribute_list(p, a, true);
        else if (cp_accept(p, "__asm") || cp_accept(p, "__asm__")) asm_label(p, a);
        else if (cp_accept(p, "__extension__")) continue;
        else return p->at != from;
    }
}

CrNull cp_nullability(Parse *p) {
    if (cp_accept(p, "_Nullable") || cp_accept(p, "__nullable")) return CR_NULLABLE;
    if (cp_accept(p, "_Nullable_result")) return CR_NULLABLE_RESULT;
    if (cp_accept(p, "_Nonnull") || cp_accept(p, "__nonnull")) return CR_NONNULL;
    if (cp_accept(p, "_Null_unspecified") || cp_accept(p, "__null_unspecified")) return CR_NULL_UNSPECIFIED;
    return CR_NULL_NONE;
}

static void say_null(CrType *t, CrNull null) {
    t->null = null == CR_NULLABLE_RESULT ? CR_NULLABLE : null;
    t->null_is_answer = null == CR_NULLABLE_RESULT;
}

const CrType *cp_with_null(CrReader *r, const CrType *t, CrNull null) {
    if (null == CR_NULL_NONE) return t;
    CrType *copy = ONE_NEW(r->arena, CrType);
    *copy = *t;
    say_null(copy, null);
    return copy;
}

static const CrType *with_const(CrReader *r, const CrType *t, bool is_const, bool is_volatile) {
    if (!is_const && !is_volatile) return t;
    CrType *copy = ONE_NEW(r->arena, CrType);
    *copy = *t;
    copy->is_const |= is_const;
    copy->is_volatile |= is_volatile;
    return copy;
}

/* ---- Records and enums ---- */

static CrEntity *add_entity(Parse *p, CrWhat what, StrView name) {
    CrEntity *e = ONE_NEW(p->r->arena, CrEntity);
    e->what = what;
    e->name = name;
    e->decl = p->decl;
    *ONE_PUSH(p->r->arena, &p->out) = e;
    return e;
}


static void field_group(Parse *p, CrRecord *rec, uint32_t *cap) {
    Specs s = {0};
    if (!cp_specifiers(p, &s, false)) { cp_fail(p, "a field that is not understood"); return; }
    do {
        CrField f = {.attrs = s.attrs};
        f.type = cp_is(&p->t[p->at], ":") || cp_is(&p->t[p->at], ";") ? s.type : cp_declarator(p, s.type, &f.name, &f.attrs);
        f.type = cp_infer_nonnull(p, f.type);
        if (cp_accept(p, ":")) {
            const CrValue v = expression(p, 2);
            f.is_bits = true;
            f.bits = (uint32_t)v.bits;
            if (!v.known) cp_fail(p, "the width of a bit field is not understood");
        }
        cp_attributes(p, &f.attrs);
        if (f.attrs.vector_lanes) f.type = apply_vector_attr(p, f.type, &f.attrs);
        const bool no_member = !f.name.len && !f.is_bits && (f.type->kind != CR_RECORD || f.type->record->tag.len);
        if (no_member) continue;                                 /* declares a type only */
        if (rec->field_count == *cap) {
            *cap = *cap ? *cap * 2 : 8;
            CrField *more = ONE_NEW_N(p->r->arena, CrField, *cap);
            if (rec->field_count) memcpy(more, rec->fields, rec->field_count * sizeof *more);
            rec->fields = more;
        }
        rec->fields[rec->field_count++] = f;
    } while (cp_accept(p, ","));
    cp_expect(p, ";");
}

static const CrType *record_type(Parse *p, bool is_union, bool *defines) {
    CrAttrs attrs = {0};
    cp_attributes(p, &attrs);
    StrView tag = sv_empty();
    if (p->t[p->at].kind == 'i') tag = p->t[p->at++].s;
    CrRecord *rec = record_of(p->r, tag, is_union);
    CrType *t = cp_new_type(p->r, CR_RECORD);
    t->record = rec;
    *defines = false;
    cp_attributes(p, &attrs);
    rec->attrs.bridged |= attrs.bridged;
    if (!cp_is(&p->t[p->at], "{")) return t;
    *defines = true;
    if (rec->defined || !p->decl) { p->at = cp_matching(p->t, p->at); return t; }
    CrEntity *e = add_entity(p, CR_TAG, tag);
    e->type = t;
    const char *brace = p->t[p->at++].s.ptr;
    uint32_t cap = 0;
    while (!p->why && !cp_is(&p->t[p->at], "}") && p->t[p->at].kind) if (!cp_accept(p, ";")) field_group(p, rec, &cap);
    cp_expect(p, "}");
    cp_attributes(p, &attrs);
    attrs.bridged |= rec->attrs.bridged;
    rec->attrs = e->attrs = attrs;
    rec->pack = pack_at(p->r, brace);
    rec->decl = p->decl;
    rec->defined = !p->why;
    return t;
}

static bool fits(uint64_t bits, bool negative, CrNumber n) {
    const uint32_t width = number_size(n) * 8;
    if (cr_is_signed(n)) {
        const int64_t v = (int64_t)bits;
        if (!negative && v < 0) return false;
        return width == 64 || (v >= -(INT64_C(1) << (width - 1)) && v < INT64_C(1) << (width - 1));
    }
    return !negative && (width == 64 || bits < UINT64_C(1) << width);
}

static bool is_real(const CrValue *v) { return v->type >= CR_HALF; }
static bool is_negative(const CrValue *v) { return cr_is_signed(v->type) && (int64_t)v->bits < 0; }

/* What an enum without a written type is stored as; `packed`: in as few bytes as it can be. */
static CrNumber enum_number(const CrEnum *e, bool packed) {
    static const CrNumber negative[] = {CR_SCHAR, CR_SHORT, CR_INT, CR_LONG}, positive[] = {CR_UCHAR, CR_USHORT, CR_UINT, CR_ULONG};
    bool any = false;
    for (uint32_t i = 0; i < e->case_count; i++) any |= is_negative(&e->cases[i]->value);
    for (uint32_t k = packed ? 0 : 2; k < 4; k++) {
        const CrNumber n = any ? negative[k] : positive[k];
        bool all = true;
        for (uint32_t i = 0; i < e->case_count; i++) all &= fits(e->cases[i]->value.bits, is_negative(&e->cases[i]->value), n);
        if (all) return n;
    }
    return any ? CR_LONG : CR_ULONG;
}

/* The type that its constants have: int if all fit, else that of the enum. */
static void type_constants(CrEnum *e) {
    const CrType *raw = cr_plain(e->raw);
    bool all = !e->fixed;
    for (uint32_t i = 0; i < e->case_count; i++) all &= fits(e->cases[i]->value.bits, is_negative(&e->cases[i]->value), CR_INT);
    for (uint32_t i = 0; i < e->case_count; i++) if (raw->kind == CR_INTEGER) e->cases[i]->value.type = all ? CR_INT : raw->number;
}

/* The constant behind `last`, in the next larger type if its own has no room; not known beyond the largest one. */
static CrValue one_more(CrValue last) {
    CrValue v = last;
    v.bits++;
    const bool sign = cr_is_signed(last.type);
    const uint64_t most = UINT64_MAX >> (64 - number_size(last.type) * 8 + sign);
    if (last.bits == most) v.type = sign ? CR_LONG : CR_ULONG;
    if (last.bits == most && number_size(last.type) == 8) v.known = false;
    return v;
}

static void enumerators(Parse *p, CrEnum *e) {
    const CrType *raw = e->raw ? cr_plain(e->raw) : NULL;
    ONE_VEC(CrEntity *) cases = {0};
    const bool typed = raw && raw->kind == CR_INTEGER;
    CrValue next = {.known = true, .type = typed ? raw->number : CR_INT};
    while (!p->why && p->t[p->at].kind == 'i') {
        CrEntity *c = ONE_NEW(p->r->arena, CrEntity);
        c->what = CR_ENUMERATOR;
        c->name = p->t[p->at++].s;
        c->decl = p->decl;
        c->of = e;
        cp_attributes(p, &c->attrs);
        *ONE_PUSH(p->r->arena, &cases) = c;
        *ONE_PUSH(p->r->arena, &p->out) = c;       /* the later ones may use it */
        c->value = next;
        if (cp_accept(p, "=")) {
            c->value = expression(p, 2);
            c->value.known &= !is_real(&c->value);
            /* An int as long as the enum is not finished, if it fits: `enum { A = 5u, B = A - 6 }` has a B of -1. */
            if (typed) c->value.type = raw->number;
            else if (fits(c->value.bits, is_negative(&c->value), CR_INT)) c->value.type = CR_INT;
        }
        if (!c->value.known) cp_fail(p, one_printf(p->r->arena, "the value of `%.*s` is not understood", (int)c->name.len, c->name.ptr));
        next = one_more(c->value);
        if (!cp_accept(p, ",")) break;
    }
    e->cases = cases.items;
    e->case_count = cases.count;
}

/* `typedef enum __attribute__((enum_extensibility(open))) E : int E; enum E : int { ... };`: all of them count. */
static void merge_enum_attributes(CrEnum *e, const CrAttrs *a) {
    e->attrs.open |= a->open;
    e->attrs.closed |= a->closed;
    e->attrs.flags |= a->flags;
    e->attrs.error_domain |= a->error_domain;
    e->attrs.swift_private |= a->swift_private;
    e->attrs.unavailable |= a->unavailable;
    e->attrs.sendable |= a->sendable;
    if (a->swift_name) e->attrs.swift_name = a->swift_name;
    if (a->odd) e->attrs.odd = a->odd;
}

static const CrType *enum_type(Parse *p, bool *defines) {
    CrAttrs attrs = {0};
    cp_attributes(p, &attrs);
    StrView tag = sv_empty();
    if (p->t[p->at].kind == 'i') tag = p->t[p->at++].s;
    CrEnum *e = enum_of(p->r, tag);
    CrType *t = cp_new_type(p->r, CR_ENUM);
    t->tag = e;
    cp_attributes(p, &attrs);
    /* `unsigned a : 3` cannot be meant: a bit field of an enum type has the name of the field before the colon. */
    if (cp_accept(p, ":")) {
        Specs raw = {0};
        if (!cp_specifiers(p, &raw, false)) { cp_fail(p, "the type of an enum is not understood"); return t; }
        if (!e->raw) { e->raw = raw.type; e->fixed = true; }
        cp_attributes(p, &attrs);
    }
    *defines = cp_is(&p->t[p->at], "{");
    if (!*defines || e->defined || !p->decl) {
        merge_enum_attributes(e, &attrs);
        if (*defines) p->at = cp_matching(p->t, p->at);
        return t;
    }
    CrEntity *entity = add_entity(p, CR_TAG, tag);
    entity->type = t;
    p->at++;
    enumerators(p, e);
    cp_expect(p, "}");
    cp_attributes(p, &attrs);
    entity->attrs = attrs;
    merge_enum_attributes(e, &attrs);
    e->decl = p->decl;
    if (!e->raw) e->raw = number(p->r, enum_number(e, attrs.packed));
    e->alone = cp_is(&p->t[p->at], ";");
    type_constants(e);
    e->defined = !p->why;
    return t;
}

/* ---- Specifiers ---- */

typedef struct Words { int longs; bool is_short, is_signed, is_unsigned, is_int, is_char, is_int128; } Words;

static bool number_word(Parse *p, Words *w, CrType **t) {
    static const struct { const char *word; CrNumber n; } floats[] = {
        {"float", CR_FLOAT}, {"double", CR_DOUBLE}, {"_Float16", CR_HALF}, {"__fp16", CR_HALF}};
    if (cp_accept(p, "long")) w->longs++;
    else if (cp_accept(p, "short")) w->is_short = true;
    else if (cp_accept(p, "signed") || cp_accept(p, "__signed") || cp_accept(p, "__signed__")) w->is_signed = true;
    else if (cp_accept(p, "unsigned")) w->is_unsigned = true;
    else if (cp_accept(p, "int")) w->is_int = true;
    else if (cp_accept(p, "char")) w->is_char = true;
    else if (cp_accept(p, "__int128")) w->is_int128 = true;
    else if (cp_accept(p, "__int128_t")) { w->is_int128 = true; w->is_signed = true; }
    else if (cp_accept(p, "__uint128_t")) { w->is_int128 = true; w->is_unsigned = true; }
    else {
        for (size_t i = 0; i < sizeof floats / sizeof floats[0]; i++) {
            if (!cp_accept(p, floats[i].word)) continue;
            *t = number(p->r, floats[i].n);
            return true;
        }
        return false;
    }
    return true;
}

static CrNumber number_of(const Words *w) {
    if (w->is_char) return w->is_unsigned ? CR_UCHAR : w->is_signed ? CR_SCHAR : CR_CHAR;
    if (w->is_short) return w->is_unsigned ? CR_USHORT : CR_SHORT;
    if (w->longs > 1) return w->is_unsigned ? CR_ULLONG : CR_LLONG;
    if (w->longs) return w->is_unsigned ? CR_ULONG : CR_LONG;
    return w->is_unsigned ? CR_UINT : CR_INT;
}

/* A class and a typedef naming the class both need a pointer, except
 * that a typedef may leave it to each declarator using the new name. */
static const CrType *class_reference(Parse *p, CrType *t, bool is_typedef) {
    while (cp_accept(p, "const")) { }
    if (!cp_accept(p, "*")) {
        if (is_typedef) t->bare_class = true;
        else cp_fail(p, "a class without a pointer");
    }
    return t;
}

static const CrType *named_type(Parse *p, StrView name, bool is_typedef) {
    static const char *const objects[] = {"id", "Class", "SEL", "instancetype"};
    for (uint32_t i = 0; i < p->type_param_count; i++) {
        if (!sv_eq(name, p->type_params[i].name)) continue;
        CrType *t = cp_new_type(p->r, CR_OBJECT);
        t->param = i;
        return t;
    }
    for (size_t i = 0; i < sizeof objects / sizeof objects[0]; i++) if (sv_eq_cstr(name, objects[i])) return cp_object(p, name, false);
    const CrDecl *d = cr_find(p->r, name, false);
    if (d ? d->is_objc : sv_eq_cstr(name, "Protocol")) return class_reference(p, cp_object(p, name, true), is_typedef);
    const CrEntity *e = cr_entity(p->r, name);
    if (!e || e->what != CR_TYPEDEF) {
        return bad(p->r, one_printf(p->r->arena, "the type `%.*s` is not known", (int)name.len, name.ptr));
    }
    CrType *t = cp_new_type(p->r, CR_ALIAS);
    t->alias = e;
    t->to = e->type;
    return e->type && e->type->bare_class ? class_reference(p, t, is_typedef) : t;
}

static bool storage_word(Parse *p, Specs *s, bool in_declaration) {
    if (cp_accept(p, "inline") || cp_accept(p, "__inline") || cp_accept(p, "__inline__")) return s->is_inline = true;
    if (cp_accept(p, "_Noreturn") || cp_accept(p, "__dead2")) return s->attrs.noreturn = true;
    if (cp_accept(p, "register") || cp_accept(p, "auto")) return true;
    if (cp_accept(p, "__kindof")) return true;
    if (cp_accept(p, "_Thread_local") || cp_accept(p, "__thread") || cp_accept(p, "_Alignas")) {
        cp_fail(p, "atomics, thread variables and _Alignas");
        return true;
    }
    if (!in_declaration) return false;
    if (cp_accept(p, "typedef")) return s->is_typedef = true;
    if (cp_accept(p, "static")) return s->is_static = true;
    if (cp_accept(p, "extern")) return s->is_extern = true;
    return false;
}

static bool const_word(Parse *p) { return cp_accept(p, "const") || cp_accept(p, "__const") || cp_accept(p, "__const__"); }
static bool volatile_word(Parse *p) { return cp_accept(p, "volatile") || cp_accept(p, "__volatile") || cp_accept(p, "__volatile__"); }

/* A word of the language, which nothing can be named. */
static bool is_c_word(StrView s) {
    static const char *const words[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern", "float", "for",
        "goto", "if", "inline", "int", "long", "register", "restrict", "return", "short", "signed", "sizeof", "static", "struct",
        "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "asm", "typeof",
        "_Alignas", "_Alignof", "_Atomic", "_BitInt", "_Bool", "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert",
        "_Thread_local", "_Float16", "_Nonnull", "_Nullable", "_Null_unspecified", "_Nullable_result",
        "__alignof", "__alignof__", "__asm", "__asm__", "__attribute", "__attribute__", "__auto_type", "__bf16", "__complex",
        "__complex__", "__const", "__const__", "__extension__", "__float128", "__fp16", "__ibm128", "__imag", "__imag__", "__inline",
        "__inline__", "__int128", "__int128_t", "__kindof", "__label__", "__real", "__real__", "__restrict", "__restrict__",
        "__signed", "__signed__", "__strong", "__thread", "__typeof", "__typeof__", "__uint128_t", "__unsafe_unretained",
        "__volatile", "__volatile__", "__weak", "__autoreleasing", "__block"};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) if (sv_eq_cstr(s, words[i])) return true;
    return false;
}

bool cp_specifiers(Parse *p, Specs *s, bool in_declaration) {
    Words w = {0};
    CrType *floating = NULL;
    const CrType *t = NULL;
    bool is_const = false, is_volatile = false, is_atomic = false, any = false, words = false, defines;
    CrNull null = CR_NULL_NONE, more;
    for (;; any = true) {
        const Tok *k = &p->t[p->at];
        if (p->why) break;
        if (cp_attributes(p, &s->attrs) || storage_word(p, s, in_declaration)) continue;
        if (k->kind != 'i') break;
        if ((more = cp_nullability(p)) != CR_NULL_NONE) { null = more; continue; }
        if (const_word(p)) { is_const = true; continue; }
        if (volatile_word(p)) { is_volatile = true; continue; }
        if (cp_accept(p, "restrict") || cp_accept(p, "__restrict") || cp_accept(p, "__restrict__")) continue;
        if (t) break;
        if (cp_is(k, "_Atomic") && !cp_is(&p->t[p->at + 1], "(")) { p->at++; is_atomic = true; continue; }
        if (number_word(p, &w, &floating)) { words = true; continue; }
        if (words) break;
        if (cp_accept(p, "_Atomic")) {
            cp_expect(p, "(");
            Specs inner = {0};
            StrView unused = {0};
            const CrType *inner_t = NULL;
            if (!cp_specifiers(p, &inner, false)) cp_fail(p, "a type in _Atomic(...)");
            else inner_t = cp_declarator(p, inner.type, &unused, &inner.attrs);
            cp_expect(p, ")");
            if (inner_t) {
                CrType *copy = ONE_NEW(p->r->arena, CrType);
                *copy = *inner_t;
                copy->is_atomic = true;
                t = copy;
            }
        } else if (cp_accept(p, "void")) t = cp_new_type(p->r, CR_VOID);
        else if (cp_accept(p, "_Bool")) t = cp_new_type(p->r, CR_BOOL);
        else if (cp_accept(p, "struct")) t = record_type(p, false, &defines);
        else if (cp_accept(p, "union")) t = record_type(p, true, &defines);
        else if (cp_accept(p, "enum")) t = enum_type(p, &defines);
        else if (is_c_word(k->s)) {
            t = bad(p->r, "a type that is not read"); cp_fail(p, t->why);
        } else { p->at++; t = named_type(p, k->s, s->is_typedef); }
    }
    if (words && p->t[p->at].kind == 'i' && is_c_word(p->t[p->at].s)) cp_fail(p, "a type that is not read");
    if (floating && floating->number == CR_DOUBLE && w.longs) floating = number(p->r, CR_LDOUBLE);
    if (words) {
        if (w.is_int128) {
            if (floating || w.is_short || w.longs || w.is_char || w.is_int || (w.is_signed && w.is_unsigned)) {
                t = bad(p->r, "a type that is not understood");
                cp_fail(p, t->why);
            } else {
                CrType *wide = bad(p->r, "a 128-bit integer");
                wide->name = sv_from_cstr(w.is_unsigned ? "unsigned __int128" : "__int128");
                wide->count = 16;
                t = wide;
            }
        } else {
            t = floating ? floating : number(p->r, number_of(&w));
        }
    }
    if (!t) return false;
    t = with_const(p->r, t, is_const, is_volatile);
    if (is_atomic && !t->is_atomic) {
        CrType *copy = ONE_NEW(p->r->arena, CrType);
        *copy = *t;
        copy->is_atomic = true;
        t = copy;
    }
    s->type = cp_with_null(p->r, t, null);
    if (s->attrs.vector_lanes) s->type = apply_vector_attr(p, s->type, &s->attrs);
    return any || t;
}

/* ---- Declarators ---- */

static bool can_be_null(const CrType *t) { return t->kind == CR_POINTER || t->kind == CR_BLOCK || t->kind == CR_OBJECT; }

/* Inside `assume_nonnull`, a pointer is not null if it is the only one of its declarator: pointers of results and of
 * aliases count, elements of arrays do not. Nothing is inferred where a type gets a name: that is up to its uses. */
static uint32_t count_pointers(const CrType *t, bool *explicit) {
    uint32_t n = 0;
    bool named = false;
    for (;; t = t->to) {
        if (!n && t->null != CR_NULL_NONE) *explicit = true;
        if (t->kind == CR_ALIAS) { named = true; continue; }
        n += can_be_null(t);
        /* What a block takes or gives back counts for itself, and so does a function that has a name. */
        if (t->kind == CR_OBJECT || t->kind == CR_BLOCK || !t->to || n > 1) return n;
        if (named && t->kind == CR_FUNCTION) return n;
    }
}

const CrType *cp_infer_nonnull(Parse *p, const CrType *t) {
    if (!p->decl || !p->decl->nonnull) return t;
    if (t->kind == CR_ARRAY) {
        CrType *copy = ONE_NEW(p->r->arena, CrType);
        *copy = *t;
        copy->to = cp_infer_nonnull(p, t->to);
        return copy;
    }
    bool explicit = false;
    if (count_pointers(t, &explicit) != 1 || explicit) return t;
    return can_be_null(cr_plain(t)) ? cp_with_null(p->r, t, CR_NONNULL) : t;
}

/* `const Bytes b`, where Bytes is an array: its elements are const. */
static bool is_const_array(const CrType *t) {
    for (; t->kind == CR_ALIAS; t = t->to) if (t->is_const) return true;
    return t->is_const;
}

/* What attributes say about a block or a function pointer. */
const CrType *cp_with_marks(Parse *p, const CrType *t, const CrAttrs *a) {
    if (a->sendable == CR_SENDABLE && cr_plain(t)->kind != CR_BLOCK && !cr_is_function_pointer(t)) {
        cp_fail(p, "a value that is @Sendable");
        return t;
    }
    if (!a->noescape && !a->sendable) return t;
    CrType *copy = ONE_NEW(p->r->arena, CrType);
    *copy = *t;
    copy->noescape |= a->noescape;
    if (a->sendable) copy->send = a->sendable;
    return copy;
}

static CrType *parameters(Parse *p) {                                 /* behind the opening parenthesis */
    CrType *f = cp_new_type(p->r, CR_FUNCTION);
    ONE_VEC(CrParam) params = {0};
    f->no_prototype = cp_is(&p->t[p->at], ")");
    while (!p->why && !cp_is(&p->t[p->at], ")")) {
        if (cp_accept(p, "...")) { f->variadic = true; break; }
        Specs s = {0};
        CrParam param = {0};
        if (!cp_specifiers(p, &s, false)) { cp_fail(p, "a parameter that is not understood"); break; }
        p->in_params = true;
        const CrType *t = cp_declarator(p, s.type, &param.name, &s.attrs);
        p->in_params = false;
        cp_attributes(p, &s.attrs);
        if (s.attrs.vector_lanes) t = apply_vector_attr(p, t, &s.attrs);
        if (t->kind == CR_VOID && !param.name.len && !params.count && cp_is(&p->t[p->at], ")")) break;
        const CrType *plain = cr_plain(t);
        const bool array = plain->kind == CR_ARRAY, function = plain->kind == CR_FUNCTION;
        if (!array) t = cp_infer_nonnull(p, t);
        if (array || function) {                                /* it is passed as a pointer */
            const bool is_const = array && is_const_array(t);
            CrType *pointer = cp_new_type(p->r, CR_POINTER);
            pointer->to = array ? (t->kind == CR_ARRAY ? cp_infer_nonnull(p, t) : plain)->to : t;
            if (is_const) pointer->to = with_const(p->r, pointer->to, true, false);
            if (t->kind == CR_ARRAY) pointer->null = t->null;
            t = pointer;
        }
        if (s.attrs.odd) cp_fail(p, s.attrs.odd);
        param.type = cp_with_marks(p, t, &s.attrs);
        *ONE_PUSH(p->r->arena, &params) = param;
        if (!cp_accept(p, ",")) break;
    }
    cp_expect(p, ")");
    f->params = params.items;
    f->param_count = params.count;
    return f;
}

static const CrType *suffixes(Parse *p, const CrType *base) {
    if (cp_accept(p, "(")) {
        CrType *f = parameters(p);
        f->to = suffixes(p, base);
        return f;
    }
    /* An array of a parameter is a pointer, whatever its size says. */
    const bool any_size = p->in_params;
    p->in_params = false;
    if (!cp_accept(p, "[")) return base;
    CrType *array = cp_new_type(p->r, CR_ARRAY);
    CrNull null;                                                 /* of the pointer that a parameter becomes */
    bool full = false;
    for (;;) {
        if (cp_accept(p, "static")) full = true;
        else if ((null = cp_nullability(p)) != CR_NULL_NONE) say_null(array, null);
        else if (!cp_accept(p, "const") && !cp_accept(p, "restrict") && !cp_accept(p, "__restrict") && !cp_accept(p, "volatile")) break;
    }
    if (full && array->null == CR_NULL_NONE) array->null = CR_NONNULL;
    if (cp_is(&p->t[p->at], "]")) {
        array->no_count = true;
    } else if (any_size) {
        array->no_count = true;
        while (p->t[p->at].kind && !cp_is(&p->t[p->at], "]")) p->at = cp_is(&p->t[p->at], "[") ? cp_matching(p->t, p->at) : p->at + 1;
    } else {
        const CrValue v = expression(p, 1);
        array->count = v.bits;
        if (!v.known || is_negative(&v)) { array->no_count = true; cp_fail(p, "the size of an array is not understood"); }
    }
    cp_expect(p, "]");
    array->to = suffixes(p, base);
    return array;
}

static bool nests(Parse *p) {                                    /* `(` opens a declarator, not parameters */
    if (!cp_is(&p->t[p->at], "(")) return false;
    const Tok *next = &p->t[p->at + 1];
    if (cp_is(next, "*") || cp_is(next, "^") || cp_is(next, "(") || cp_is(next, "__attribute__")) return true;
    const uint32_t back = p->at++;
    const bool type = cp_starts_type(p);
    p->at = back;
    return next->kind == 'i' && !type;
}

static const CrType *pointers(Parse *p, const CrType *t, CrAttrs *attrs) {
    for (;;) {
        cp_attributes(p, attrs);
        const bool block = cp_is(&p->t[p->at], "^");
        if (!cp_accept(p, "*") && !cp_accept(p, "^")) return t;
        CrType *pointer = cp_new_type(p->r, block ? CR_BLOCK : CR_POINTER);
        pointer->to = t;
        t = pointer;
        for (;;) {
            const CrNull null = cp_nullability(p);
            if (null != CR_NULL_NONE) say_null(pointer, null);
            else if (const_word(p)) pointer->is_const = true;
            else if (volatile_word(p)) pointer->is_volatile = true;
            else if (!cp_accept(p, "restrict") && !cp_accept(p, "__restrict") && !cp_accept(p, "__restrict__") &&
                     !cp_attributes(p, attrs)) break;
        }
    }
}

const CrType *cp_declarator(Parse *p, const CrType *base, StrView *name, CrAttrs *attrs) {
    if (++p->depth > 64) { cp_fail(p, "a declarator that is nested too deeply"); return base; }
    const CrType *t = pointers(p, base, attrs);
    if (nests(p)) {
        const uint32_t inside = p->at + 1;
        p->in_params = false;
        p->at = cp_matching(p->t, p->at);
        t = suffixes(p, t);
        const uint32_t behind = p->at;
        p->at = inside;
        t = cp_declarator(p, t, name, attrs);
        cp_expect(p, ")");
        p->at = behind;
    } else {
        if (p->t[p->at].kind == 'i' && is_c_word(p->t[p->at].s)) cp_fail(p, "a word of C where a name would stand");
        else if (p->t[p->at].kind == 'i') *name = p->t[p->at++].s;
        cp_attributes(p, attrs);
        t = suffixes(p, t);
    }
    p->depth--;
    return t;
}

const CrType *cp_type_name(Parse *p) {
    Specs s = {0};
    StrView name = sv_empty();
    if (!cp_specifiers(p, &s, false)) { cp_fail(p, "a type that is not understood"); return bad(p->r, "a type that is not understood"); }
    const CrType *t = cp_declarator(p, s.type, &name, &s.attrs);
    if (s.attrs.odd) cp_fail(p, s.attrs.odd);
    return cp_with_marks(p, t, &s.attrs);
}

bool cp_starts_type(Parse *p) {
    static const char *const words[] = {"void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool",
                                        "struct", "union", "enum", "const", "volatile", "_Atomic", "id", "Class", "SEL",
                                        "__signed", "_Float16", "__int128", "__int128_t", "__uint128_t", "__unsafe_unretained", "register"};
    const Tok *t = &p->t[p->at];
    if (t->kind != 'i') return false;
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) if (cp_is(t, words[i])) return true;
    const CrDecl *d = cr_find(p->r, t->s, false);
    if (!d) return false;
    if (d->is_objc) return true;
    if (d->state == 1) {
        for (uint32_t i = 0; i < p->out.count; i++) if (sv_eq(p->out.items[i]->name, t->s)) return p->out.items[i]->what == CR_TYPEDEF;
        return false;
    }
    const CrEntity *e = cr_entity(p->r, t->s);
    return e && e->what == CR_TYPEDEF;
}

/* ---- Constant expressions ---- */

static CrValue integer(CrNumber type, uint64_t bits) {
    if (type == CR_INT) bits = (uint64_t)(int64_t)(int32_t)bits;
    if (type == CR_UINT) bits = (uint32_t)bits;
    return (CrValue){.known = true, .type = type, .bits = bits};
}

static CrValue literal(StrView s) {
    char text[64];
    if (s.len >= sizeof text) return (CrValue){0};
    memcpy(text, s.ptr, s.len);
    text[s.len] = '\0';
    const bool hex = text[0] == '0' && (text[1] | 32) == 'x', binary = text[0] == '0' && (text[1] | 32) == 'b';
    char *end;
    if (strpbrk(text, hex ? ".pP" : ".eE") && !binary) {
        const double v = strtod(text, &end);
        const char suffix = (char)(*end | 32);
        if (*end && (end[1] || (suffix != 'f' && suffix != 'l'))) return (CrValue){0};
        const CrNumber type = suffix == 'f' ? CR_FLOAT : suffix == 'l' ? CR_LDOUBLE : CR_DOUBLE;
        return (CrValue){.known = true, .type = type, .real = type == CR_FLOAT ? (double)strtof(text, NULL) : v};
    }
    const uint64_t v = strtoull(binary ? text + 2 : text, &end, binary ? 2 : 0);
    bool is_unsigned = false;
    int longs = 0;
    for (; *end; end++) {
        if ((*end | 32) == 'u' && !is_unsigned) is_unsigned = true;
        else if ((*end | 32) == 'l' && longs < 2) longs++;
        else return (CrValue){0};
    }
    static const CrNumber order[] = {CR_INT, CR_UINT, CR_LONG, CR_ULONG, CR_LLONG, CR_ULLONG};
    const bool decimal = text[0] != '0';
    for (size_t i = (size_t)longs * 2; i < 6; i++) {
        if (is_unsigned && cr_is_signed(order[i])) continue;
        if (!is_unsigned && decimal && !cr_is_signed(order[i])) continue;
        if (fits(v, false, order[i])) return integer(order[i], v);
    }
    return (CrValue){0};
}

static CrValue character(StrView s) {
    static const char names[] = "n\nt\tr\ra\ab\bf\fv\v\\\\''\"\"";
    if (s.len == 3) return integer(CR_INT, (uint64_t)(int64_t)(signed char)s.ptr[1]);
    if (s.len < 4 || s.ptr[1] != '\\') return (CrValue){0};
    const bool hex = s.ptr[2] == 'x';
    if (hex || (s.ptr[2] >= '0' && s.ptr[2] <= '7')) {
        char *end;
        const char *digits = s.ptr + 2 + hex;
        const unsigned long v = isxdigit((unsigned char)*digits) ? strtoul(digits, &end, hex ? 16 : 8) : 256;
        return v < 256 && end == s.ptr + s.len - 1 ? integer(CR_INT, (uint64_t)(int64_t)(signed char)v) : (CrValue){0};
    }
    if (s.len != 4) return (CrValue){0};
    for (size_t i = 0; i + 1 < sizeof names; i += 2) if (names[i] == s.ptr[2]) return integer(CR_INT, (uint64_t)names[i + 1]);
    return (CrValue){0};
}

/* A number of C as a floating one, rounded once. */
static double as_real(const CrValue *v, CrNumber type) {
    if (is_real(v)) return type == CR_FLOAT ? (double)(float)v->real : v->real;
    if (type == CR_FLOAT) return cr_is_signed(v->type) ? (double)(float)(int64_t)v->bits : (double)(float)v->bits;
    return cr_is_signed(v->type) ? (double)(int64_t)v->bits : (double)v->bits;
}

static CrValue convert(CrReader *r, CrValue v, const CrType *to) {
    to = cr_plain(to);
    if (to->kind == CR_ENUM && (cr_complete_enum(r, to->tag) || to->tag->raw)) to = cr_plain(to->tag->raw);
    if (to->kind == CR_BOOL) return integer(CR_INT, is_real(&v) ? v.real != 0 : v.bits != 0);
    if (to->kind == CR_FLOATING && to->number != CR_HALF) {
        return (CrValue){.known = v.known, .type = to->number, .real = as_real(&v, to->number)};
    }
    if (to->kind != CR_INTEGER) return (CrValue){0};
    uint64_t bits = v.bits;
    if (is_real(&v)) {
        if (!(v.real > -9.2e18 && v.real < 9.2e18)) return (CrValue){0};
        bits = (uint64_t)(int64_t)v.real;
        if (!fits(bits, (int64_t)bits < 0, to->number)) return (CrValue){0};     /* C does not say what that is */
    }
    const uint32_t shift = 64 - number_size(to->number) * 8;
    bits = cr_is_signed(to->number) ? (uint64_t)((int64_t)(bits << shift) >> shift) : bits << shift >> shift;
    return (CrValue){.known = v.known, .type = to->number, .bits = bits};
}

static CrValue promoted(CrValue v) { return v.known && !is_real(&v) && v.type < CR_INT ? integer(CR_INT, v.bits) : v; }

static CrValue size_of(Parse *p) {
    uint64_t size;
    uint32_t align;
    if (!cp_is(&p->t[p->at], "(")) return (CrValue){0};
    p->at++;
    if (!cp_starts_type(p)) return (CrValue){0};
    const CrType *t = cp_type_name(p);
    cp_expect(p, ")");
    if (p->why || !cr_layout(p->r, t, &size, &align)) return (CrValue){0};
    return integer(CR_ULONG, size);
}

static CrValue named_value(Parse *p, StrView name) {
    for (uint32_t i = p->out.count; i-- > 0;) {
        if (p->out.items[i]->what == CR_ENUMERATOR && sv_eq(p->out.items[i]->name, name)) return p->out.items[i]->value;
    }
    const CrEntity *e = cr_entity(p->r, name);
    return e && e->what == CR_ENUMERATOR ? e->value : (CrValue){0};
}

static CrValue operand(Parse *p) {
    const Tok *t = &p->t[p->at++];
    CrValue v = {0};
    if (++p->depth > 200) { cp_fail(p, "an expression that is nested too deeply"); return v; }
    if (t->kind == 'n') v = literal(t->s);
    else if (t->kind == 'c') v = character(t->s);
    else if (cp_is(t, "sizeof")) v = size_of(p);
    else if (t->kind == 'i') v = named_value(p, t->s);
    else if (cp_is(t, "(")) {
        if (cp_starts_type(p)) {
            const CrType *to = cp_type_name(p);
            cp_expect(p, ")");
            v = operand(p);
            if (v.known) v = convert(p->r, v, to);
        } else {
            v = expression(p, 0);
            cp_expect(p, ")");
        }
    } else if (cp_is(t, "-") || cp_is(t, "~") || cp_is(t, "+") || cp_is(t, "!")) {
        v = promoted(operand(p));
        if (cp_is(t, "!") && v.known) v = integer(CR_INT, is_real(&v) ? v.real == 0 : v.bits == 0);
        else if (is_real(&v)) { if (cp_is(t, "~")) v.known = false; else if (cp_is(t, "-")) v.real = -v.real; }
        else if (v.known && !cp_is(t, "+")) v = integer(v.type, cp_is(t, "-") ? 0 - v.bits : ~v.bits);
    } else {
        p->at--;
    }
    p->depth--;
    return v;
}

static int binding(const Tok *t) {
    static const struct { const char *op; int binds; } table[] = {
        {"?", 2}, {"||", 3}, {"&&", 4}, {"|", 5}, {"^", 6}, {"&", 7}, {"==", 8}, {"!=", 8}, {"<", 9}, {">", 9}, {"<=", 9},
        {">=", 9}, {"<<", 10}, {">>", 10}, {"+", 11}, {"-", 11}, {"*", 12}, {"/", 12}, {"%", 12}};
    if (t->kind != 'p') return 0;
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) if (cp_is(t, table[i].op)) return table[i].binds;
    return 0;
}

static CrValue truth(bool v) {
    CrValue r = integer(CR_INT, v);
    r.is_bool = true;
    return r;
}

static CrValue calculate_real(const char *op, double a, double b, CrNumber type) {
    CrValue v = {.known = true, .type = type};
    switch (op[0]) {
        case '+': v.real = a + b; break;
        case '-': v.real = a - b; break;
        case '*': v.real = a * b; break;
        case '/': v.real = a / b; break;
        case '<': return op[1] == '<' ? (CrValue){0} : truth(op[1] ? a <= b : a < b);
        case '>': return op[1] == '>' ? (CrValue){0} : truth(op[1] ? a >= b : a > b);
        case '=': return truth(a == b);
        case '!': return truth(a != b);
        default: return (CrValue){0};
    }
    if (type == CR_FLOAT) v.real = (double)(float)v.real;
    return v;
}

/* CrNumber goes up by rank, the unsigned type behind the signed one; a wider signed type holds all of a narrower one. */
static CrNumber common_type(CrNumber a, CrNumber b) {
    const CrNumber high = a > b ? a : b, low = a > b ? b : a;
    return cr_is_signed(high) && !cr_is_signed(low) && number_size(low) == number_size(high) ? (CrNumber)(high + 1) : high;
}

static CrValue calculate(const char *op, CrValue a, CrValue b) {
    if (!a.known || !b.known) return (CrValue){0};
    a = promoted(a);
    b = promoted(b);
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        const bool x = is_real(&a) ? a.real != 0 : a.bits != 0, y = is_real(&b) ? b.real != 0 : b.bits != 0;
        return truth(op[0] == '&' ? x && y : x || y);
    }
    if (is_real(&a) || is_real(&b)) {
        const CrNumber type = !is_real(&a) ? b.type : !is_real(&b) ? a.type : a.type > b.type ? a.type : b.type;
        return calculate_real(op, as_real(&a, type), as_real(&b, type), type);
    }
    const uint32_t width = number_size(a.type) * 8;
    if (!strcmp(op, "<<") || !strcmp(op, ">>")) {
        if (b.bits >= width) return (CrValue){0};
        if (op[0] == '<') return integer(a.type, a.bits << b.bits);
        return integer(a.type, cr_is_signed(a.type) ? (uint64_t)((int64_t)a.bits >> b.bits) : a.bits >> b.bits);
    }
    const CrNumber type = common_type(a.type, b.type);
    const bool is_signed = cr_is_signed(type);
    const uint64_t x = integer(type, a.bits).bits, y = integer(type, b.bits).bits;
    const int64_t sx = (int64_t)x, sy = (int64_t)y;
    switch (op[0]) {
        case '+': return integer(type, x + y);
        case '-': return integer(type, x - y);
        case '*': return integer(type, x * y);
        case '/': case '%':
            if (!y || (is_signed && sy == -1 && sx == INT64_MIN)) return (CrValue){0};
            if (op[0] == '/') return integer(type, is_signed ? (uint64_t)(sx / sy) : x / y);
            return integer(type, is_signed ? (uint64_t)(sx % sy) : x % y);
        case '&': return integer(type, x & y);
        case '|': return integer(type, x | y);
        case '^': return integer(type, x ^ y);
        case '=': return truth(x == y);
        case '!': return truth(x != y);
        case '<': return truth(op[1] ? (is_signed ? sx <= sy : x <= y) : (is_signed ? sx < sy : x < y));
        case '>': return truth(op[1] ? (is_signed ? sx >= sy : x >= y) : (is_signed ? sx > sy : x > y));
        default: return (CrValue){0};
    }
}

/* Operators that bind at least as strongly as `least`; 2 leaves out nothing but the comma. */
static CrValue expression(Parse *p, int least) {
    CrValue v = operand(p);
    for (int binds; !p->why && (binds = binding(&p->t[p->at])) && binds >= least;) {
        const Tok *t = &p->t[p->at++];
        if (binds == 2) {
            const CrValue yes = expression(p, 0);
            cp_expect(p, ":");
            const CrValue no = expression(p, 2);
            const bool which = is_real(&v) ? v.real != 0 : v.bits != 0;
            const CrNumber type = common_type(promoted(yes).type, promoted(no).type);
            const bool known = v.known && yes.known && no.known && !is_real(&yes) && !is_real(&no);
            v = known ? integer(type, which ? yes.bits : no.bits) : (CrValue){0};
            continue;
        }
        char op[3] = {t->s.ptr[0], t->s.len > 1 ? t->s.ptr[1] : '\0', '\0'};
        v = calculate(op, v, expression(p, binds + 1));
    }
    return v;
}

/* ---- Declarations ---- */

static void note_alias(CrEntity *e) {
    const CrType *t = e->type;
    if (t->kind == CR_RECORD && !t->record->tag.len && !t->record->alias) t->record->alias = e;
    if (t->kind == CR_ENUM && !t->tag->tag.len && !t->tag->alias) t->tag->alias = e;
}

static void initial_value(Parse *p, CrEntity *e) {
    e->has_init = true;
    if (cp_is(&p->t[p->at], "{") || p->t[p->at].kind == 's' || cp_is(&p->t[p->at], "@")) {
        while (p->t[p->at].kind && !cp_is(&p->t[p->at], ",") && !cp_is(&p->t[p->at], ";")) {
            p->at = cp_is(&p->t[p->at], "{") ? cp_matching(p->t, p->at) : p->at + 1;
        }
        return;
    }
    const CrValue v = expression(p, 2);
    if (v.known) e->value = convert(p->r, v, e->type);
}

static void declaration(Parse *p) {
    Specs s = {0};
    if (cp_is(&p->t[p->at], "_Static_assert") || cp_is(&p->t[p->at], "static_assert")) return;
    if (cp_is(&p->t[p->at], "extern") && p->t[p->at + 1].kind == 's') { cp_fail(p, "`extern \"C\"`"); return; }
    if (!cp_specifiers(p, &s, true)) { cp_fail(p, "a declaration that is not understood"); return; }
    if (cp_accept(p, ";")) return;
    do {
        CrEntity *e = ONE_NEW(p->r->arena, CrEntity);
        e->attrs = s.attrs;
        e->decl = p->decl;
        e->type = cp_declarator(p, s.type, &e->name, &e->attrs);
        cp_attributes(p, &e->attrs);
        if (e->attrs.vector_lanes) e->type = apply_vector_attr(p, e->type, &e->attrs);
        const bool function = e->type->kind == CR_FUNCTION;
        e->what = s.is_typedef ? CR_TYPEDEF : function || cr_plain(e->type)->kind == CR_FUNCTION ? CR_FUNC : CR_VAR;
        e->is_static = s.is_static;
        e->is_extern = s.is_extern;
        e->is_inline = s.is_inline;
        if (function && !s.is_typedef) {
            CrType *copy = ONE_NEW(p->r->arena, CrType);
            *copy = *e->type;
            copy->to = cp_infer_nonnull(p, copy->to);
            e->type = copy;
        } else if (!s.is_typedef) {
            e->type = cp_infer_nonnull(p, e->type);
        }
        if (e->what == CR_FUNC && !function) cp_fail(p, "a function that is declared through an alias");
        if (!e->name.len) { cp_fail(p, "a declaration without a name"); return; }
        if ((e->what == CR_FUNC || e->what == CR_VAR) && !e->attrs.symbol)
            e->attrs.symbol = find_extname(p->r, e->name, p->decl->text.ptr);
        *ONE_PUSH(p->r->arena, &p->out) = e;
        if (e->what == CR_TYPEDEF) note_alias(e);
        if (cp_accept(p, "=")) initial_value(p, e);
        if (function && cp_is(&p->t[p->at], "{")) { e->has_body = true; return; }
    } while (!p->why && cp_accept(p, ","));
    cp_expect(p, ";");
}

const Tok *cp_lex_all(CrReader *r, StrView text, uint32_t *count) {
    Toks toks = {0};
    const char *p = text.ptr, *end = p + text.len;
    for (Tok t;;) {
        p = lex(p, end, &t);
        *ONE_PUSH(r->arena, &toks) = t;
        if (!t.kind) break;
    }
    if (count) *count = toks.count - 1;
    return toks.items;
}

/* The body of a function is not needed here. */
static StrView head_of(const CrDecl *d) {
    if (!d->has_body) return d->text;
    const char *end = d->text.ptr + d->text.len;
    int depth = 0;
    Tok t;
    for (const char *p = lex(d->text.ptr, end, &t); t.kind; p = lex(p, end, &t)) {
        if (cp_is(&t, "(")) depth++;
        else if (cp_is(&t, ")")) depth--;
        else if (!depth && cp_is(&t, "{")) return sv_make(d->text.ptr, (uint32_t)(p - d->text.ptr));
    }
    return d->text;
}

static void read_decl(CrReader *r, CrDecl *d) {
    if (d->state) return;
    d->state = 1;
    Parse p = {.r = r, .decl = d, .t = cp_lex_all(r, head_of(d), NULL)};
    if (d->is_objc) cp_objc(&p);
    else declaration(&p);
    d->entities = p.out.items;
    d->entity_count = p.out.count;
    d->why = p.why;
    d->state = 2;
}

const CrObjc *cr_objc(CrReader *r, const CrDecl *d) {
    CrDecl *own = &r->decls.items[d - r->decls.items];
    read_decl(r, own);
    return own->why ? NULL : own->objc;
}

const CrDecl *cr_at(CrReader *r, uint32_t i) {
    read_decl(r, &r->decls.items[i]);
    return &r->decls.items[i];
}

static const CrEntity *entity_in(CrReader *r, CrDecl *d, StrView name) {
    if (!d || d->state == 1) return NULL;
    read_decl(r, d);
    if (d->why) return NULL;
    for (uint32_t i = 0; i < d->entity_count; i++) {
        if (d->entities[i]->what != CR_TAG && sv_eq(d->entities[i]->name, name)) return d->entities[i];
    }
    return NULL;
}

const CrEntity *cr_entity(CrReader *r, StrView name) { return entity_in(r, find_decl(r, name, ORDINARY), name); }

const CrEntity *cr_next(CrReader *r, StrView name, uint32_t *at, const char **why) {
    uint32_t i = *at ? r->names.items[*at - 1].next : r->buckets[hash_name(name, ORDINARY) & (r->bucket_count - 1)];
    for (; i; i = r->names.items[i - 1].next) {
        const NameEntry *e = &r->names.items[i - 1];
        if (e->space != ORDINARY || !sv_eq(e->name, name)) continue;
        CrDecl *d = &r->decls.items[e->decl];
        const CrEntity *found = entity_in(r, d, name);
        if (d->why) *why = d->why;
        *at = i;
        if (found) return found;
    }
    return NULL;
}

bool cr_complete(CrReader *r, CrRecord *rec) {
    if (!rec->defined && rec->tag.len) {
        CrDecl *d = find_decl(r, rec->tag, TAG);
        if (d) read_decl(r, d);
    }
    return rec->defined;
}

bool cr_unread(CrReader *r, CrRecord *rec) {
    if (!rec->tag.len || cr_complete(r, rec)) return false;
    for (uint32_t i = r->buckets[hash_name(rec->tag, TAG) & (r->bucket_count - 1)]; i; i = r->names.items[i - 1].next) {
        const NameEntry *e = &r->names.items[i - 1];
        if (e->space == TAG && e->rank == 2 && sv_eq(e->name, rec->tag)) return true;
    }
    return false;
}

bool cr_complete_enum(CrReader *r, CrEnum *e) {
    if (!e->defined && e->tag.len) {
        CrDecl *d = find_decl(r, e->tag, TAG);
        if (d) read_decl(r, d);
    }
    return e->defined;
}

/* ---- Macros ---- */

typedef struct MacroState { enum { MACRO_NEW = 0, MACRO_BUSY, MACRO_NONE, MACRO_ODD, MACRO_KNOWN } state; CrConstant c; } MacroState;

static const CrConstant *constant_of(CrReader *r, const ClangMacro *m, bool *odd);

static bool give_up(bool *odd) { *odd = true; return false; }

/* `INT_MAX` in a header whose text does not hold the macro: another module does, or clang itself. */
static bool unknown_name(CrReader *r, const Tok *t, bool *odd) {
    return t->kind == 'i' && !cr_find(r, t->s, false) && give_up(odd);
}

/* `sign` may be NULL. The value keeps the type of the literal; the cast only says how it is shown. */
static bool signed_literal(const Tok *sign, const Tok *digits, CrConstant *out, bool *odd) {
    CrValue v = literal(digits->s);
    if (!v.known) return give_up(odd);
    if (sign && cp_is(sign, "~") && is_real(&v)) return false;
    if (is_real(&v)) v.real = sign && cp_is(sign, "-") ? -v.real : v.real;
    else if (sign && !cp_is(sign, "+")) v = integer(v.type, cp_is(sign, "-") ? 0 - v.bits : ~v.bits);
    out->value = v;
    return true;
}

static bool macro_operand(CrReader *r, const Tok *t, CrConstant *out, bool *odd) {
    if (t->kind == 'n') return signed_literal(NULL, t, out, odd) && !is_real(&out->value);
    const ClangMacro *m = t->kind == 'i' ? find_macro(r, t->s) : NULL;
    const CrConstant *c = m ? constant_of(r, m, odd) : NULL;
    if (!m) (void)unknown_name(r, t, odd);
    if (!c || c->text || is_real(&c->value)) return false;
    *out = *c;
    return true;
}

/* Not the rules of C: the wider operand decides, then the unsigned one, then the first; and that is also the type that
 * the result is shown with. Shifts are no exception, and shift out everything if they are too wide. */
static bool macro_operation(const Tok *op, const CrConstant *a, const CrConstant *b, CrConstant *out, bool *odd) {
    const uint32_t wa = number_size(a->value.type), wb = number_size(b->value.type);
    const bool second = wa < wb || (wa == wb && cr_is_signed(a->value.type) && !cr_is_signed(b->value.type));
    const CrConstant *wins = second ? b : a;
    const CrNumber type = wins->value.type;
    const CrValue x = integer(type, a->value.bits), y = integer(type, b->value.bits);
    const bool shift = cp_is(op, "<<") || cp_is(op, ">>");
    if (cp_is(op, "%") || cp_is(op, "!=") || binding(op) <= 2) return false;
    if ((cp_is(op, "/") && !y.bits) || (shift && is_negative(&y))) return false;
    if (shift && y.bits >= number_size(type) * 8) {
        if (cp_is(op, ">>") && is_negative(&x)) return give_up(odd);
        *out = (CrConstant){.value = integer(type, 0), .shown = wins->shown};
    } else {
        const char text[3] = {op->s.ptr[0], op->s.len > 1 ? op->s.ptr[1] : '\0', '\0'};
        const CrValue v = calculate(text, x, y);
        if (!v.known) return give_up(odd);
        *out = (CrConstant){.value = v, .shown = v.is_bool ? NULL : wins->shown};
    }
    if (out->value.is_bool) out->value.type = CR_LONG;
    else out->value.is_bool = wins->value.is_bool;
    return true;
}

/* `(name)` in front of the rest. */
static bool macro_cast(CrReader *r, const Tok *t, const CrType **cast, bool *odd) {
    Parse p = {.r = r, .t = t, .at = 1};
    if (!cp_starts_type(&p)) return give_up(odd);
    *cast = cp_type_name(&p);
    const CrKind kind = cr_plain(*cast)->kind;
    return (!p.why && (kind == CR_INTEGER || kind == CR_FLOATING)) || give_up(odd);
}

/* One literal with or without a sign, two operands and an operator, another macro; a cast in front of it. */
static bool read_macro(CrReader *r, const ClangMacro *m, CrConstant *out, bool *odd) {
    uint32_t n;
    const Tok *t = cp_lex_all(r, sv_from_cstr(m->body), &n);
    const CrType *cast = NULL;
    if (n > 2 && cp_is(&t[0], "(") && cp_is(&t[n - 1], ")")) { t++; n -= 2; }
    if (n > 3 && cp_is(&t[0], "(") && t[1].kind == 'i' && cp_is(&t[2], ")")) {
        if (!macro_cast(r, t, &cast, odd)) return false;
        t += 3;
        n -= 3;
    }
    const ClangMacro *other = n == 1 && t[0].kind == 'i' ? find_macro(r, t[0].s) : NULL;
    const CrConstant *c = other ? constant_of(r, other, odd) : NULL;
    if (c) { *out = *c; return true; }                               /* the cast is lost */
    if (n == 1 && !other) (void)unknown_name(r, &t[0], odd);
    const bool prefixed = n == 2 && cp_is(&t[0], "u8");
    if ((n == 1 || prefixed) && t[n - 1].kind == 's') {
        if (cast) return false;
        out->text = cp_string_in(r, &t[n - 1]);
        return true;
    }
    if ((n == 1 && t[0].kind == 'c') || (n == 2 && cp_is(&t[0], "@"))) return give_up(odd);
    if (n == 3) {
        CrConstant a = {0}, b = {0};
        return macro_operand(r, &t[0], &a, odd) && macro_operand(r, &t[2], &b, odd) && macro_operation(&t[1], &a, &b, out, odd);
    }
    const bool sign = n == 2 && (cp_is(&t[0], "-") || cp_is(&t[0], "+") || cp_is(&t[0], "~"));
    if (!(n == 1 || sign) || t[n - 1].kind != 'n') return false;
    out->shown = cast;
    return signed_literal(sign ? &t[0] : NULL, &t[n - 1], out, odd);
}

/* NULL: it becomes no constant. */
static const CrConstant *constant_of(CrReader *r, const ClangMacro *m, bool *odd) {
    if (!r->macros) r->macros = ONE_NEW_N(r->arena, MacroState, r->text->macro_count);
    MacroState *s = &r->macros[m - r->text->macros];
    if (s->state == MACRO_NEW) {
        bool unsure = false;
        CrConstant c = {0};
        s->state = MACRO_BUSY;
        const bool ok = read_macro(r, m, &c, &unsure);
        s->c = c;
        s->state = ok ? MACRO_KNOWN : unsure ? MACRO_ODD : MACRO_NONE;
    }
    *odd |= s->state == MACRO_ODD;
    return s->state == MACRO_KNOWN ? &s->c : NULL;
}

/* The value as the type it is shown with. The stock compiler reports a constant that does not fit where it is used. */
static bool show_constant(CrReader *r, CrConstant *c) {
    const CrType *to = c->shown ? cr_plain(c->shown) : NULL;
    const bool real = is_real(&c->value);
    if (c->value.is_bool) c->value.bits = c->value.bits != 0;
    if (!to || c->text) return true;
    /* A literal of fewer digits goes through its decimal text, which is not done here. */
    if (to->kind == CR_FLOATING && real && number_size(to->number) > number_size(c->value.type)) return false;
    if (to->kind == CR_INTEGER && (real || !fits(c->value.bits, is_negative(&c->value), to->number))) return false;
    c->value = convert(r, c->value, to);
    return c->value.known;
}

bool cr_macro(CrReader *r, const ClangMacro *m, CrConstant *out, bool *odd) {
    *odd = false;
    const CrConstant *c = constant_of(r, m, odd);
    if (!c) return false;
    *out = *c;
    return show_constant(r, out) || give_up(odd);
}
