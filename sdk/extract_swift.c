/* extract_swift.c: copies the Swift interface of a module and writes the facts of the stock
 * compiler's tree dump that no text states: <M>.swiftinterface and <M>.decls.tsv. */
#include "sdk_build.h"
#include "sdk_demangle.h"
#include "target.h"

#include <ftw.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define DECLS_HEADER "#start\tend\tkind\tname\tusr\textended_usr\tinterface_type\tflags\taccess\tgeneric_signature\trequirement_signature\tconformances\tparams"

typedef struct Buf { char *s; size_t len, cap; } Buf;

typedef struct Row { uint32_t start; char *line; } Row;

/* The dump has no generic signature for an extension. So in the text that the compiler reads, each one
 * has another extension of the same type and conditions in front, with only this member. The signature
 * of the member is that of both. */
#define MARK "__signature_"

typedef struct Mark { uint32_t at, removed; } Mark;   /* where one ends in that text, and the bytes added so far */

typedef struct Dump {
    SdkJson *json;
    Mark *marks;
    size_t mark_count, mark_cap;
    char *signature;             /* of the last mark */
    bool marked;                 /* the next extension has a signature, or none for sure */
    Row *rows;
    size_t count, cap;
    const char *why;             /* why reading stopped */
    char detail[160];
} Dump;

typedef struct Decl {
    char *kind, *usr, *type, *access, *extended;
    Buf name, flags, generics, requirements, conformances, params;
    uint32_t start, end;
    char last[64];               /* the last key that was read */
    bool implicit, takes_args, lost;
} Decl;

static void *check(void *p) {
    if (!p) { fprintf(stderr, "sdk extract: out of memory\n"); exit(2); }
    return p;
}

static void add(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->s = check(realloc(b->s, b->cap));
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}

static void add_str(Buf *b, const char *s) { add(b, s, strlen(s)); }
static void add_view(Buf *b, StrView s) { add(b, s.ptr, s.len); }

static void add_word(Buf *b, char between, const char *word) {
    if (b->len) add(b, &between, 1);
    add_str(b, word);
}

static bool stop(Dump *d, const char *why, StrView detail) {
    if (!d->why) {
        d->why = why;
        snprintf(d->detail, sizeof(d->detail), "%.*s", (int)(detail.len < 100 ? detail.len : 100), detail.ptr);
    }
    return false;
}

/* ---- Reading values ---- */

static bool expect(Dump *d, SdkJsonToken want) {
    return sdk_json_next(d->json) == want || stop(d, "unexpected token", sdk_json_text(d->json));
}

static bool skip(Dump *d) { return sdk_json_skip(d->json) || stop(d, "unexpected token", sv_empty()); }

static char *copy_text(const Dump *d) {
    StrView t = sdk_json_text(d->json);
    char *s = check(malloc((size_t)t.len + 1));
    memcpy(s, t.ptr, t.len);
    s[t.len] = 0;
    return s;
}

static bool read_string(Dump *d, char **out) {
    if (!expect(d, SDK_JSON_STR)) return false;
    free(*out);
    *out = copy_text(d);
    return true;
}

/* true, or "true": the dump has both */
static bool read_flag(Dump *d, bool *out) {
    SdkJsonToken t = sdk_json_next(d->json);
    if (t == SDK_JSON_STR && sv_eq_cstr(sdk_json_text(d->json), "true")) t = SDK_JSON_TRUE;
    if (t == SDK_JSON_STR && sv_eq_cstr(sdk_json_text(d->json), "false")) t = SDK_JSON_FALSE;
    if (t != SDK_JSON_TRUE && t != SDK_JSON_FALSE) return stop(d, "true or false expected", sdk_json_text(d->json));
    *out = t == SDK_JSON_TRUE;
    return true;
}

static bool read_number(Dump *d, uint32_t *out) {
    if (!expect(d, SDK_JSON_NUM)) return false;
    StrView t = sdk_json_text(d->json);
    uint64_t v = 0;
    for (uint32_t i = 0; i < t.len; i++) {
        if (t.ptr[i] < '0' || t.ptr[i] > '9' || v > UINT32_MAX) return stop(d, "offset expected", t);
        v = v * 10 + (uint64_t)(t.ptr[i] - '0');
    }
    *out = (uint32_t)v;
    return v <= UINT32_MAX || stop(d, "offset expected", t);
}

/* The next key of an object: 1, 0 at its end, -1 when the stream is damaged. */
static int next_key(Dump *d, char key[64]) {
    SdkJsonToken t = sdk_json_next(d->json);
    if (t == SDK_JSON_OBJ_END) return 0;
    StrView s = sdk_json_text(d->json);
    if (t != SDK_JSON_KEY) { stop(d, "key expected", s); return -1; }
    snprintf(key, 64, "%.*s", (int)(s.len < 63 ? s.len : 63), s.ptr);
    return 1;
}

/* The next object of a list: 1, 0 at its end, -1 */
static int next_object(Dump *d) {
    SdkJsonToken t = sdk_json_next(d->json);
    if (t == SDK_JSON_ARR_END) return 0;
    if (t == SDK_JSON_OBJ) return 1;
    stop(d, "object expected", sdk_json_text(d->json));
    return -1;
}

static bool read_range(Dump *d, uint32_t *start, uint32_t *end) {
    char key[64];
    int more;
    if (!expect(d, SDK_JSON_OBJ)) return false;
    while ((more = next_key(d, key)) > 0) {
        if (strcmp(key, "start") == 0) { if (!read_number(d, start)) return false; }
        else if (strcmp(key, "end") == 0) { if (!read_number(d, end)) return false; }
        else if (!skip(d)) return false;
    }
    return more == 0;
}

/* {"name":"f"} or {"special":"init"} */
static bool read_base_name(Dump *d, Buf *out) {
    char key[64];
    int more;
    if (!expect(d, SDK_JSON_OBJ)) return false;
    while ((more = next_key(d, key)) > 0) {
        if (strcmp(key, "name") == 0 || strcmp(key, "special") == 0) {
            if (!expect(d, SDK_JSON_STR)) return false;
            add_view(out, sdk_json_text(d->json));
        } else if (!skip(d)) return false;
    }
    return more == 0;
}

/* f(_:to:), without parentheses when no argument is listed */
static bool read_name(Dump *d, Buf *out, bool *has_args) {
    char key[64];
    int more;
    Buf args = {0};
    bool ok = expect(d, SDK_JSON_OBJ);
    while (ok && (more = next_key(d, key)) != 0) {
        if (more < 0) ok = false;
        else if (strcmp(key, "base_name") == 0) ok = read_base_name(d, out);
        else if (strcmp(key, "args") == 0) {
            ok = expect(d, SDK_JSON_ARR);
            *has_args = true;
            for (SdkJsonToken t; ok && (t = sdk_json_next(d->json)) != SDK_JSON_ARR_END;) {
                StrView s = sdk_json_text(d->json);
                if (t != SDK_JSON_STR) { ok = stop(d, "label expected", s); break; }
                add_view(&args, s.len ? s : sv_from_cstr("_"));
                add_str(&args, ":");
            }
        } else ok = skip(d);
    }
    if (ok && *has_args) { add_str(out, "("); if (args.s) add_str(out, args.s); add_str(out, ")"); }
    free(args.s);
    return ok;
}

/* ---- Signatures, conformances, parameters ---- */

/* kind:first:second, where second is a type, a protocol's usr or a layout */
static bool read_requirement(Dump *d, Buf *out) {
    char key[64], *kind = NULL, *first = NULL, *second = NULL;
    int more = 0;
    bool ok = true;
    while (ok && (more = next_key(d, key)) > 0) {
        if (strcmp(key, "_kind") == 0) ok = skip(d);
        else if (strcmp(key, "kind") == 0) ok = read_string(d, &kind);
        else if (strcmp(key, "first_type") == 0) ok = read_string(d, &first);
        else if (strcmp(key, "protocol") == 0 || strcmp(key, "second_type") == 0 || strcmp(key, "layout") == 0) ok = read_string(d, &second);
        else ok = stop(d, "unknown field of a requirement", sv_from_cstr(key));
    }
    if (ok && more == 0) {
        add_word(out, ' ', kind ? kind : "");
        add_str(out, ":");
        add_str(out, first ? first : "");
        add_str(out, ":");
        add_str(out, second ? second : "");
    }
    free(kind);
    free(first);
    free(second);
    return ok && more == 0;
}

static bool read_requirements(Dump *d, Buf *out) {
    if (!expect(d, SDK_JSON_ARR)) return false;
    int more;
    while ((more = next_object(d)) > 0) if (!read_requirement(d, out)) return false;
    return more == 0;
}

/* "$sxD $sq_D|conforms_to:$sxD:s:SQ" */
static bool read_signature(Dump *d, Buf *out) {
    char key[64];
    int more;
    Buf reqs = {0};
    bool ok = expect(d, SDK_JSON_OBJ);
    while (ok && (more = next_key(d, key)) != 0) {
        if (more < 0) ok = false;
        else if (strcmp(key, "generic_params") == 0) {
            ok = expect(d, SDK_JSON_ARR);
            for (SdkJsonToken t; ok && (t = sdk_json_next(d->json)) != SDK_JSON_ARR_END;) {
                if (t != SDK_JSON_STR) { ok = stop(d, "type expected", sdk_json_text(d->json)); break; }
                if (out->len) add_str(out, " ");
                add_view(out, sdk_json_text(d->json));
            }
        } else if (strcmp(key, "generic_reqs") == 0 || strcmp(key, "requirements") == 0) ok = read_requirements(d, &reqs);
        else if (strcmp(key, "_kind") == 0 || strcmp(key, "typealiases") == 0) ok = skip(d);
        else ok = stop(d, "unknown field of a signature", sv_from_cstr(key));
    }
    if (ok) { add_str(out, "|"); if (reqs.s) add_str(out, reqs.s); }
    free(reqs.s);
    return ok;
}

/* explicit:s:SQ+unchecked */
static bool read_conformance(Dump *d, Buf *out) {
    char key[64], *source = NULL, *protocol = NULL;
    int more = 0;
    Buf flags = {0};
    bool ok = true;
    while (ok && (more = next_key(d, key)) > 0) {
        if (strcmp(key, "source_kind") == 0) ok = read_string(d, &source);
        else if (strcmp(key, "protocol") == 0) ok = read_string(d, &protocol);
        else if (strcmp(key, "unchecked") == 0 || strcmp(key, "unavailable") == 0 || strcmp(key, "preconcurrency") == 0 ||
                 strcmp(key, "unsafe") == 0 || strcmp(key, "suppressed") == 0) {
            bool on = false;
            ok = read_flag(d, &on);
            if (on) { add_str(&flags, "+"); add_str(&flags, key); }
        } else ok = skip(d);
    }
    if (ok && more == 0) {
        add_word(out, ' ', source ? source : "");
        add_str(out, ":");
        add_str(out, protocol ? protocol : "");
        if (flags.s) add_str(out, flags.s);
    }
    free(source);
    free(protocol);
    free(flags.s);
    return ok && more == 0;
}

static bool read_inherits(Dump *d, Buf *out) {
    char key[64];
    int more;
    if (!expect(d, SDK_JSON_OBJ)) return false;
    while ((more = next_key(d, key)) > 0) {
        if (strcmp(key, "conformances") != 0) { if (!skip(d)) return false; continue; }
        if (!expect(d, SDK_JSON_ARR)) return false;
        int item;
        while ((item = next_object(d)) > 0) if (!read_conformance(d, out)) return false;
        if (item < 0) return false;
    }
    return more == 0;
}

/* "label name type" for each parameter */
static bool read_param(Dump *d, Buf *out) {
    char key[64], *label = NULL, *type = NULL;
    int more = 0;
    Buf name = {0}, flags = {0};
    bool ok = true, args = false;
    while (ok && (more = next_key(d, key)) > 0) {
        if (strcmp(key, "apiName") == 0) ok = read_string(d, &label);
        else if (strcmp(key, "interface_type") == 0) ok = read_string(d, &type);
        else if (strcmp(key, "name") == 0) ok = read_name(d, &name, &args);
        else if (strcmp(key, "inout") == 0 || strcmp(key, "variadic") == 0) {
            bool on = false;
            ok = read_flag(d, &on);
            if (on) { add_str(&flags, "+"); add_str(&flags, key); }
        } else ok = skip(d);
    }
    if (ok && more == 0) {
        add_word(out, ' ', label ? label : "_");
        add_str(out, ":");
        add_str(out, name.s ? name.s : "_");
        add_str(out, ":");
        add_str(out, type ? type : "");
        if (flags.s) add_str(out, flags.s);
    }
    free(label);
    free(type);
    free(name.s);
    free(flags.s);
    return ok && more == 0;
}

static bool read_params(Dump *d, Decl *decl) {
    char key[64];
    int more;
    decl->takes_args = true;
    if (!expect(d, SDK_JSON_OBJ)) return false;
    while ((more = next_key(d, key)) > 0) {
        if (strcmp(key, "params") != 0) { if (!skip(d)) return false; continue; }
        if (!expect(d, SDK_JSON_ARR)) return false;
        int item;
        while ((item = next_object(d)) > 0) if (!read_param(d, &decl->params)) return false;
        if (item < 0) return false;
    }
    return more == 0;
}

/* ---- Declarations ---- */

static bool read_decls(Dump *d, uint32_t container);

/* "s:4Test1AV" from the type "$s4Test1AVyxGD" */
static char *extended_usr(const char *type) {
    if (!type) return NULL;
    Arena arena;
    arena_init(&arena, 4096);
    StrView n = sdk_demangle_nominal(&arena, sv_from_cstr(type));
    char *s = NULL;
    if (n.len > 2) {
        s = check(malloc((size_t)n.len + 1));
        memcpy(s, n.ptr, n.len);
        s[0] = 's';
        s[1] = ':';
        s[n.len] = 0;
    }
    arena_free(&arena);
    return s;
}

static void add_field(Buf *b, const char *s, bool last) {
    for (; s && *s; s++) {
        if (*s == '\t') add_str(b, "\\t");
        else if (*s == '\n') add_str(b, "\\n");
        else if (*s == '\\') add_str(b, "\\\\");
        else add(b, s, 1);
    }
    add(b, last ? "\n" : "\t", 1);
}

static char *decl_line(const Decl *c, uint32_t container) {
    Buf b = {0};
    char at[64];
    snprintf(at, sizeof(at), "%u\t%u\t", c->implicit ? container : c->start, c->implicit ? container : c->end);
    add_str(&b, at);
    add_str(&b, c->kind);
    add_str(&b, "\t");
    char *extended = extended_usr(c->extended);
    const char *fields[] = { c->name.s, c->usr, extended, c->type, c->flags.s, c->access, c->generics.s, c->requirements.s,
                             c->conformances.s, c->implicit ? c->params.s : NULL };
    size_t count = sizeof(fields) / sizeof(fields[0]);
    for (size_t i = 0; i < count; i++) add_field(&b, fields[i], i + 1 == count);
    free(extended);
    return b.s;
}

static void free_decl(Decl *c) {
    char *all[] = { c->kind, c->usr, c->type, c->access, c->extended, c->name.s, c->flags.s, c->generics.s,
                    c->requirements.s, c->conformances.s, c->params.s };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) free(all[i]);
}

static bool is_in(const char *s, const char *const *list) {
    for (; *list; list++) if (strcmp(s, *list) == 0) return true;
    return false;
}
#define IS_IN(s, ...) is_in((s), (const char *const[]){ __VA_ARGS__, NULL })

static bool read_accessors(Dump *d, Decl *c);

static bool read_field(Dump *d, Decl *c, const char *key) {
    bool has_args = false;
    if (strcmp(key, "usr") == 0) return read_string(d, &c->usr);
    if (strcmp(key, "range") == 0) return read_range(d, &c->start, &c->end);
    if (strcmp(key, "interface_type") == 0) return read_string(d, &c->type);
    if (strcmp(key, "access") == 0) return read_string(d, &c->access);
    if (strcmp(key, "extended_type") == 0) return read_string(d, &c->extended);
    if (strcmp(key, "generic_signature") == 0) return read_signature(d, &c->generics);
    if (strcmp(key, "requirement_signature") == 0) return read_signature(d, &c->requirements);
    if (strcmp(key, "accessors") == 0) return read_accessors(d, c);
    if (strcmp(key, "inherits") == 0) return read_inherits(d, &c->conformances);
    if (strcmp(key, "params") == 0) return read_params(d, c);
    if (strcmp(key, "name") == 0) {
        if (!read_name(d, &c->name, &has_args)) return false;
        c->takes_args = has_args;
        return true;
    }
    if (strcmp(key, "members") == 0) return read_decls(d, c->implicit ? 0 : c->start);
    if (!*key) c->lost = true;       /* a mistake of the dump, see sdk_json.c */
    if (IS_IN(key, "implicit", "designated", "convenience", "static", "final", "failable", "resilient", "actor")) {
        bool on = false;
        if (!read_flag(d, &on)) return false;
        if (on) add_word(&c->flags, ',', key);
        if (on && strcmp(key, "implicit") == 0) c->implicit = true;
        return true;
    }
    return skip(d);
}

static bool finish_object(Dump *d) {
    char key[64];
    int more;
    while ((more = next_key(d, key)) > 0) if (!skip(d)) return false;
    return more == 0;
}

/* A variable has no signature of its own, but its accessors have the one it lives under. */
static bool read_accessors(Dump *d, Decl *c) {
    char key[64];
    if (!expect(d, SDK_JSON_ARR)) return false;
    int item, more = 0;
    while ((item = next_object(d)) > 0) {
        while ((more = next_key(d, key)) > 0) {
            bool wanted = !c->generics.s && strcmp(key, "generic_signature") == 0;
            if (!(wanted ? read_signature(d, &c->generics) : skip(d))) return false;
        }
        if (more < 0) return false;
    }
    return item == 0;
}

/* The offset in the text without marks. */
static uint32_t without_marks(const Dump *d, uint32_t at) {
    size_t low = 0, high = d->mark_count;
    while (low < high) {
        size_t mid = (low + high) / 2;
        if (d->marks[mid].at <= at) low = mid + 1; else high = mid;
    }
    return low ? at - d->marks[low - 1].removed : at;
}

/* True for a mark, which is no declaration of the module. */
static bool take_mark(Dump *d, Decl *c) {
    if (!c->name.s || strncmp(c->name.s, MARK, sizeof(MARK) - 1) != 0) return false;
    free(d->signature);
    d->signature = c->generics.s;
    c->generics = (Buf){0};
    d->marked = true;
    return true;
}

static bool take_signature(Dump *d, Decl *c) {
    if (!d->marked) return stop(d, "extension without a mark", c->usr ? sv_from_cstr(c->usr) : sv_empty());
    free(c->generics.s);
    c->generics = (Buf){ d->signature, d->signature ? strlen(d->signature) : 0, 0 };
    d->signature = NULL;
    d->marked = false;
    return true;
}

/* One object of a list of declarations; its opening brace is read. */
static bool read_decl(Dump *d, uint32_t container) {
    char key[64];
    Decl c = {0};
    if (next_key(d, key) <= 0 || strcmp(key, "_kind") != 0) return stop(d, "_kind expected", sv_empty());
    if (!read_string(d, &c.kind)) return false;
    size_t n = strlen(c.kind);
    if (n > 5 && strcmp(c.kind + n - 5, "_decl") == 0) c.kind[n - 5] = 0;
    /* What these hold is listed again beside them, or is not a declaration. */
    if (IS_IN(c.kind, "import", "pattern_binding", "enum_case", "accessor")) {
        free(c.kind);
        return finish_object(d);
    }
    if (d->count == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 1024;
        d->rows = check(realloc(d->rows, d->cap * sizeof(*d->rows)));
    }
    size_t row = d->count++;
    d->rows[row] = (Row){ 0, NULL };
    int more = 0;
    bool ok = true, extension = strcmp(c.kind, "extension") == 0, was_marked = d->marked;
    while (ok && (more = next_key(d, key)) > 0) {
        ok = read_field(d, &c, key);
        if (*key) memcpy(c.last, key, sizeof(key));
    }
    ok = ok && more == 0;
    if (ok && !IS_IN(c.kind, "struct", "class", "enum", "protocol", "extension", "func", "constructor", "destructor",
                     "subscript", "var", "enum_element", "typealias", "associated_type", "macro", "infix_operator",
                     "prefix_operator", "postfix_operator", "precedence_group"))
        ok = stop(d, "unknown kind of declaration", sv_from_cstr(c.kind));
    /* A mark, or the extension that was made for one */
    if (ok && (take_mark(d, &c) || (extension && !was_marked && d->marked))) { free_decl(&c); return true; }
    ok = ok && (!extension || take_signature(d, &c));
    if (ok) {
        c.start = without_marks(d, c.start);
        c.end = without_marks(d, c.end);
        if (IS_IN(c.kind, "func", "constructor", "subscript")) c.takes_args = true;
        if (c.lost) fprintf(stderr, "%s at %u: the dump lost the names of the fields after `%s`\n", c.name.s, c.start, c.last);
        if (c.name.s && c.takes_args && strcmp(c.kind, "destructor") != 0 && c.name.s[c.name.len - 1] != ')') add_str(&c.name, "()");
        d->rows[row].start = c.start;
        d->rows[row].line = decl_line(&c, without_marks(d, container));
    }
    free_decl(&c);
    return ok;
}

static bool read_decls(Dump *d, uint32_t container) {
    if (!expect(d, SDK_JSON_ARR)) return false;
    int more;
    while ((more = next_object(d)) > 0) if (!read_decl(d, container)) return false;
    return more == 0;
}

static bool read_dump(Dump *d) {
    char key[64];
    int more;
    bool found = false;
    if (!expect(d, SDK_JSON_OBJ)) return false;
    while ((more = next_key(d, key)) > 0) {
        if (strcmp(key, "items") == 0) { found = true; if (!read_decls(d, 0)) return false; }
        else if (!skip(d)) return false;
    }
    if (more == 0 && !found) return stop(d, "no items", sv_empty());
    return more == 0;
}

/* ---- Files ---- */

__attribute__((format(printf, 3, 4)))
static bool say(char *err, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
    return false;
}

__attribute__((format(printf, 1, 2)))
static char *format(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = check(malloc((size_t)n + 1));
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return s;
}

/* "arm64-apple-ios27.3-simulator" names files "arm64-apple-ios-simulator" */
static char *interface_file(const char *target) {
    Buf b = {0};
    for (int dash = 0; *target; target++) {
        if (*target == '-') dash++;
        if (dash == 2 && ((*target >= '0' && *target <= '9') || *target == '.')) continue;
        add(&b, target, 1);
    }
    add_str(&b, ".swiftinterface");
    return b.s;
}

static struct { const char *dir, *file; char *found; } search;   /* nftw has no other way */

static int visit(const char *path, const struct stat *st, int type, struct FTW *at) {
    (void)st;
    if (type != FTW_D || strcmp(path + at->base, search.dir) != 0) return 0;
    char *file = format("%s/%s", path, search.file);
    if (access(file, R_OK) == 0) { search.found = file; return 1; }
    free(file);
    return 0;
}

/* Frameworks hide what is in usr/lib/swift, as in the stock compiler. */
static char *find_interface(const SdkExtract *x, const char *module, const char *file) {
    static const char *const roots[] = { "System/Library/Frameworks", "System/Library/SubFrameworks",
        "System/Cryptexes/OS/System/Library/Frameworks", "Developer/Library/Frameworks" };
    for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        char *p = format("%s/%s/%s.framework/Modules/%s.swiftmodule/%s", x->sdk, roots[i], module, module, file);
        if (access(p, R_OK) == 0) return p;
        free(p);
    }
    char *p = format("%s/usr/lib/swift/%s.swiftmodule/%s", x->sdk, module, file);
    if (access(p, R_OK) == 0) return p;
    free(p);
    Arena a;
    arena_init(&a, 1u << 12);
    const char *beside = sdk_platform_folder(&a, x, 0), *modules = sdk_platform_folder(&a, x, 1);
    p = beside ? format("%s/%s.framework/Modules/%s.swiftmodule/%s", beside, module, module, file) : NULL;
    if (p && access(p, R_OK) != 0) { free(p); p = NULL; }
    if (!p && modules) p = format("%s/%s.swiftmodule/%s", modules, module, file);
    arena_free(&a);
    if (p && access(p, R_OK) == 0) return p;
    free(p);
    char *dir = format("%s.swiftmodule", module), *root = format("%s/", x->sdk);
    search.dir = dir;
    search.file = file;
    search.found = NULL;
    nftw(root, visit, 32, FTW_PHYS);
    free(dir);
    free(root);
    return search.found;
}

static bool read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char block[1 << 14];
    for (size_t n; (n = fread(block, 1, sizeof(block), f)) > 0;) add(out, block, n);
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

/* Another process may be reading the file that this one replaces. */
static bool write_file(const char *path, const char *s, size_t n) {
    char *part = format("%s.%d", path, (int)getpid());
    FILE *f = fopen(part, "wb");
    bool ok = f && fwrite(s, 1, n, f) == n;
    if (f) ok = fclose(f) == 0 && ok;
    ok = ok && rename(part, path) == 0;
    if (!ok) unlink(part);
    free(part);
    return ok;
}

/* ---- Running the compiler ---- */

typedef struct Args { char **v; size_t count, cap; } Args;

static void add_arg(Args *a, char *s) {
    if (a->count + 1 >= a->cap) {
        a->cap = a->cap ? a->cap * 2 : 64;
        a->v = check(realloc(a->v, a->cap * sizeof(*a->v)));
    }
    a->v[a->count++] = s;
    a->v[a->count] = NULL;
}

static void free_args(Args *a) {
    for (size_t i = 0; i < a->count; i++) free(a->v[i]);
    free(a->v);
}

/* The next word of a command line, with quotes and backslashes as a shell reads them. NULL at the
 * end of the line. */
static char *flag_word(const char **at) {
    const char *p = *at;
    while (*p == ' ') p++;
    if (!*p || *p == '\n') return NULL;
    Buf b = {0};
    add(&b, "", 0);
    for (char quote = 0; *p && *p != '\n' && (quote || *p != ' '); p++) {
        if (*p == quote) quote = 0;
        else if (!quote && (*p == '"' || *p == '\'')) quote = *p;
        else if (*p == '\\' && quote != '\'' && p[1] && p[1] != '\n') add(&b, ++p, 1);
        else add(&b, p, 1);
    }
    *at = p;
    return b.s;
}

/* The interface's own flags, without those that are given in another way. */
static bool add_flags(Args *a, const char *text) {
    const char *key = "// swift-module-flags:", *p = strstr(text, key);
    if (!p) return false;
    p += strlen(key);
    bool drop = false;
    for (char *w; (w = flag_word(&p)) != NULL;) {
        bool named = IS_IN(w, "-target", "-module-name");
        if (drop || named) free(w);
        else add_arg(a, w);
        drop = named && !drop;
    }
    return true;
}

/* A framework outside of the usual folders is only found when its folder is named. */
static void add_framework_folder(Args *a, const char *path) {
    const char *end = strstr(path, ".framework/");
    if (!end || strstr(path, "/System/Library/Frameworks/")) return;
    while (end > path && end[-1] != '/') end--;
    add_arg(a, format("-F"));
    add_arg(a, format("%.*s", (int)(end - path), path));
}

static bool dump_args(Args *a, const SdkExtract *x, const char *module, const char *path, const char *input, const char *text) {
    add_arg(a, format("%s/swift-frontend", x->toolchain_bin));
    const char *fixed[] = { "-dump-ast", "-dump-ast-format", "json", "-target", x->target, "-sdk", x->sdk,
                            "-module-cache-path", x->cache, "-module-name", module, "-suppress-warnings",
                            "-disable-objc-attr-requires-foundation-module" };
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) add_arg(a, format("%s", fixed[i]));
    if (!add_flags(a, text)) return false;
    add_framework_folder(a, path);
    add_arg(a, format("%s", input));
    return true;
}

static char *rows_text(const Dump *d, size_t *len) {
    Buf b = {0};
    add_str(&b, DECLS_HEADER "\n");
    for (size_t i = 0; i < d->count; i++) if (d->rows[i].line) add_str(&b, d->rows[i].line);
    *len = b.len;
    return b.s;
}

/* The header of an extension that starts on this line, up to its brace; empty: none starts here. */
static StrView extension_header(const char *line, const char *end) {
    const char *p = line;
    while (end > line && (end[-1] == ' ' || end[-1] == '\r')) end--;
    if (end - line > 1 && end[-1] == '}') end--;
    if (end == line || end[-1] != '{') return sv_empty();
    end--;
    for (size_t n = strlen("extension "); p + n <= end; p++)
        if (memcmp(p, "extension ", n) == 0 && (p == line || (*line == '@' && p[-1] == ' ')))
            return sv_make(line, (uint32_t)(end - line));
    return sv_empty();
}

static const char *find_in(StrView s, const char *what) {
    size_t n = strlen(what);
    for (const char *p = s.ptr; p + n <= s.ptr + s.len; p++) if (memcmp(p, what, n) == 0) return p;
    return NULL;
}

/* The header without what it states: `extension A : P where T : Q` gives `extension A where T : Q`.
 * Unavailable itself, it may extend a type that is not available. */
static void add_mark(Dump *d, StrView header, Buf *out) {
    size_t before = out->len;
    const char *where = find_in(header, " where "), *end = header.ptr + header.len;
    StrView head = sv_make(header.ptr, (uint32_t)((where ? where : end) - header.ptr));
    const char *stated = find_in(head, " : ");
    add_str(out, "@available(*, unavailable) ");
    add(out, head.ptr, stated ? (size_t)(stated - head.ptr) : head.len);
    if (where) add(out, where, (size_t)(end - where));
    char mark[64];
    snprintf(mark, sizeof(mark), " { typealias " MARK "%zu = () }\n", d->mark_count);
    add_str(out, mark);
    if (d->mark_count == d->mark_cap) {
        d->mark_cap = d->mark_cap ? d->mark_cap * 2 : 256;
        d->marks = check(realloc(d->marks, d->mark_cap * sizeof(*d->marks)));
    }
    uint32_t removed = d->mark_count ? d->marks[d->mark_count - 1].removed : 0;
    d->marks[d->mark_count++] = (Mark){ (uint32_t)out->len, removed + (uint32_t)(out->len - before) };
}

/* `@available(iOS 17, *) @frozen`, and no declaration behind it. */
static bool only_attributes(const char *p, const char *end) {
    while (p < end && *p == '@') {
        while (p < end && *p != ' ' && *p != '(') p++;
        bool quoted = false;
        for (int open = 0; p < end && (*p == '(' || open); p++) {
            if (*p == '\\' && quoted) p++;
            else if (*p == '"') quoted = !quoted;
            else if (!quoted) open += (*p == '(') - (*p == ')');
        }
        while (p < end && *p == ' ') p++;
    }
    return p >= end;
}

static void add_marks(Dump *d, const Buf *text, Buf *out) {
    const char *end = text->s + text->len, *attrs = NULL;    /* lines with attributes just before this one */
    for (const char *line = text->s; line < end;) {
        const char *stop_at = memchr(line, '\n', (size_t)(end - line)), *next = stop_at ? stop_at + 1 : end;
        StrView header = extension_header(line, stop_at ? stop_at : end);
        if (header.len) {
            StrView before = attrs ? sv_make(attrs, (uint32_t)(line - attrs)) : sv_empty();
            out->len -= before.len;
            add_mark(d, header, out);
            add(out, before.len ? before.ptr : "", before.len);
        }
        if (*line != '@' || header.len || !only_attributes(line, stop_at ? stop_at : end)) attrs = NULL;
        else if (!attrs) attrs = line;
        add(out, line, (size_t)(next - line));
        line = next;
    }
}

static bool run_dump(const SdkExtract *x, const char *module, const char *path, const char *input, const char *text, Dump *d, char *err, size_t cap) {
    Args a = {0};
    int pid = 0;
    if (!dump_args(&a, x, module, path, input, text)) { free_args(&a); return say(err, cap, "module flags not understood"); }
    FILE *f = sdk_run_about(x, module, a.v, &pid);
    free_args(&a);
    if (!f) return say(err, cap, "swift-frontend cannot be started");
    d->json = sdk_json_open(f);
    bool ok = read_dump(d);
    if (!ok) say(err, cap, "tree dump: %s: %s", d->why ? d->why : "ends early", d->detail);
    sdk_json_close(d->json);
    if (!sdk_run_end(f, pid) && ok) ok = say(err, cap, "swift-frontend failed");
    return ok;
}

/* The file has the name of the real one: names of private declarations are made from it. */
static bool dump_with_marks(const SdkExtract *x, const char *module, const char *path, const Buf *text, Dump *d, char *err, size_t cap) {
    Buf marked = {0};
    add_marks(d, text, &marked);
    char *dir = format("%s/.%s.%d", x->out, module, (int)getpid()), *input = format("%s/%s", dir, strrchr(path, '/') + 1);
    bool ok = mkdir(dir, 0700) == 0 && write_file(input, marked.s ? marked.s : "", marked.len);
    ok = (ok || say(err, cap, "%s: cannot be written", input)) && run_dump(x, module, path, input, text->s, d, err, cap);
    unlink(input);
    rmdir(dir);
    free(dir);
    free(input);
    free(marked.s);
    return ok;
}

bool sdk_extract_swift(const SdkExtract *x, const char *module, char *err, size_t cap) {
    char *file = interface_file(x->target), *path = find_interface(x, module, file);
    if (!path && sdk_target_takes_arm64e(x->target)) {
        char *near = format("arm64e%s", file + 5);
        free(file);
        file = near;
        path = find_interface(x, module, file);
    }
    char *copy = format("%s/%s.swiftinterface", x->out, module), *table = format("%s/%s.decls.tsv", x->out, module);
    Buf text = {0};
    Dump d = {0};
    bool ok = path || say(err, cap, "no %s in the SDK", file);
    ok = ok && (read_file(path, &text) || say(err, cap, "%s: cannot be read", path));
    ok = ok && (write_file(copy, text.s, text.len) || say(err, cap, "%s: cannot be written", copy));
    ok = ok && dump_with_marks(x, module, path, &text, &d, err, cap);
    if (ok) {
        size_t n;
        char *s = rows_text(&d, &n);
        ok = write_file(table, s, n) || say(err, cap, "%s: cannot be written", table);
        free(s);
    }
    for (size_t i = 0; i < d.count; i++) free(d.rows[i].line);
    free(d.rows);
    free(d.marks);
    free(d.signature);
    free(text.s);
    free(file);
    free(path);
    free(copy);
    free(table);
    return ok;
}
