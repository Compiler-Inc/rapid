/*
 * tt_text.c: reads the plain nodes of the text forms and the types and names in them, see tt_text.h.
 */
#include "tt_text.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>

/* ---- Reading ---- */

void tx_fail_at(TxReader *r, uint32_t line, uint32_t col, const char *fmt, ...) {
    if (r->error) return;
    char text[512];             /* a message; cut if a name in it is very long */
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    r->error = one_printf(r->cx->arena, "%u:%u: %s", line, col, text);
}

uint32_t tx_column(const TxReader *r) { return (uint32_t)(r->p - r->line_start) + 1; }

void tx_skip_space(TxReader *r) {
    for (;; r->p++) {
        if (r->p[0] == '/' && r->p[1] == '/') r->p += strcspn(r->p, "\n");
        if (*r->p == '\n') {
            r->line++;
            r->line_start = r->p + 1;
        } else if (*r->p != ' ' && *r->p != '\t' && *r->p != '\r') {
            return;
        }
    }
}

static bool is_word_char(char c) { return isalnum((unsigned char)c) || (c && strchr("_:.,?", c)); }

StrView tx_read_word(TxReader *r) {
    const char *from = r->p;
    while (is_word_char(*r->p)) r->p++;
    return sv_make(from, (uint32_t)(r->p - from));
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* After the opening quote; to behind the closing one. */
static StrView read_string(TxReader *r) {
    size_t raw = 0;
    while (r->p[raw] && r->p[raw] != '"') raw += r->p[raw] == '\\' && r->p[raw + 1] ? 2 : 1;
    char *out = one_alloc(r->cx->arena, raw + 1);
    uint32_t n = 0;
    const char *end = r->p + raw;
    while (r->p < end) {
        char c = *r->p++;
        if (c == '\n') {
            r->line++;
            r->line_start = r->p;
        }
        if (c == '\\') {
            c = *r->p++;
            if (c == 'x') {
                int hi = hex_digit(r->p[0]), lo = hi < 0 ? -1 : hex_digit(r->p[1]);
                if (lo < 0) {
                    tx_fail_at(r, r->line, tx_column(r), "two hexadecimal digits have to follow \\x");
                    break;
                }
                c = (char)(hi * 16 + lo);
                r->p += 2;
            } else if (c != '"' && c != '\\') {
                if (!r->plain_escapes) tx_fail_at(r, r->line, tx_column(r), "unknown escape in a string");
                out[n++] = '\\';
            }
        }
        out[n++] = c;
    }
    r->p = end;
    if (*r->p == '"') r->p++;
    else tx_fail_at(r, r->line, tx_column(r), "a string does not end");
    return sv_make(out, n);
}

static void append(TxNode *parent, TxNode *child) {
    if (parent->last) parent->last->next = child;
    else parent->first = parent->cursor = child;
    parent->last = child;
}

static void read_children(TxReader *r, TxNode *n, char close) {
    for (;;) {
        tx_skip_space(r);
        if (*r->p == close) {
            r->p++;
            return;
        }
        if (!*r->p) tx_fail(r, n, "this has no closing '%c'", close);
        TxNode *child = r->error ? NULL : tx_read_node(r);
        if (!child) return;
        append(n, child);
    }
}

bool tx_has_key(const TxNode *n, const char *key) {
    for (const TxNode *c = n->first; c; c = c->next)
        if (sv_eq_cstr(c->key, key)) return true;
    return false;
}

/* `(func @"name" ...` is a statement, `(func ty=.. ref=..` a value. */
static bool declares_func(const TxNode *n) {
    for (const TxNode *c = n->first; c; c = c->next)
        if (c->kind == TX_REF && !c->key.len) return true;
    return false;
}

static void read_list(TxReader *r, TxNode *n) {
    tx_skip_space(r);
    n->text = tx_read_word(r);
    if (!n->text.len) tx_fail(r, n, "a word has to follow '('");
    TxFunc *outer = r->open_func, *f = NULL;
    if (sv_eq_cstr(n->text, "func")) {
        f = ONE_NEW(r->cx->arena, TxFunc);
        f->node = n;
        f->outer = outer;
        r->open_func = f;
        *ONE_PUSH(r->cx->arena, &r->funcs) = f;         /* before the ones inside it */
    }
    read_children(r, n, ')');
    r->open_func = outer;
    if (f && declares_func(n)) n->func = f;
}

static void read_ref_text(TxReader *r, TxNode *n) {
    n->text = read_string(r);
    if (r->p[0] != '#' || r->p[1] != '"') return;
    r->p += 2;
    n->overload = read_string(r);
}

/* NULL after a mistake. */
bool tx_has_room(TxReader *r, const TxNode *n) {
    if (!tt_stack_left()) tx_fail(r, n, "this is nested too deeply");
    return !r->error;
}

TxNode *tx_read_node(TxReader *r) {
    tx_skip_space(r);
    TxNode *n = ONE_NEW(r->cx->arena, TxNode);
    n->line = r->line;
    n->col = tx_column(r);
    if (!tx_has_room(r, n)) return NULL;
    StrView word = tx_read_word(r);
    if (word.len && *r->p == '=') {
        n->key = word;
        word = sv_empty();
        r->p++;
        tx_skip_space(r);
    }
    char c = *r->p;
    if (word.len || is_word_char(c)) {
        n->kind = TX_WORD;
        n->text = word.len ? word : tx_read_word(r);
        return n;
    }
    if (c) r->p++;
    if (c == '(') {
        read_list(r, n);
    } else if (c == '{') {
        n->kind = TX_GROUP;
        read_children(r, n, '}');
    } else if (c == '"') {
        n->kind = TX_STRING;
        n->text = read_string(r);
    } else if (c == '@' && *r->p == '"') {
        r->p++;
        n->kind = TX_REF;
        read_ref_text(r, n);
    } else {
        tx_fail(r, n, "this is no node");
        return NULL;
    }
    return n;
}

/* ---- Looking into a node. Each marks what it takes; `finish` complains about the rest. ---- */

TxNode *tx_take(const TxNode *n, const char *key) {
    for (TxNode *c = n->first; c; c = c->next) {
        if (!sv_eq_cstr(c->key, key) || c->used) continue;
        c->used = true;
        return c;
    }
    return NULL;
}

TxNode *tx_take_kind(TxReader *r, const TxNode *n, const char *key, TxNodeKind kind) {
    TxNode *c = tx_take(n, key);
    if (!c || c->kind == kind) return c;
    tx_fail(r, c, "%s= wants another kind of value", key);
    return NULL;
}

bool tx_take_flag(const TxNode *n, const char *word) {
    for (TxNode *c = n->first; c; c = c->next) {
        if (c->kind != TX_WORD || c->key.len || c->used || !sv_eq_cstr(c->text, word)) continue;
        c->used = true;
        return true;
    }
    return false;
}

/* The next child without a key that is no flag. */
TxNode *tx_positional(TxNode *n) {
    while (n->cursor && (n->cursor->used || n->cursor->key.len || n->cursor->kind == TX_WORD)) n->cursor = n->cursor->next;
    TxNode *c = n->cursor;
    if (!c) return NULL;
    c->used = true;
    n->cursor = c->next;
    return c;
}

TxNode *tx_need_positional(TxReader *r, TxNode *n, TxNodeKind kind, const char *what) {
    TxNode *c = tx_positional(n);
    if (c && c->kind == kind) return c;
    tx_fail(r, c ? c : n, "%s is missing in (%.*s", what, TX_SV(n->text));
    return NULL;
}

void tx_finish(TxReader *r, const TxNode *n) {
    for (const TxNode *c = n->first; c && !r->error; c = c->next) {
        if (c->used) continue;
        StrView what = c->key.len ? c->key : c->text;
        tx_fail(r, c, "`%.*s` does not belong into `%.*s`", TX_SV(what), TX_SV(n->text));
    }
}

uint32_t tx_to_number(TxReader *r, const TxNode *n, StrView text, uint32_t *used) {
    uint64_t v = 0;
    uint32_t i = 0;
    for (; i < text.len && text.ptr[i] >= '0' && text.ptr[i] <= '9' && v <= UINT32_MAX; i++)
        v = v * 10 + (uint32_t)(text.ptr[i] - '0');
    if (!i || v > UINT32_MAX) tx_fail(r, n, "a number is expected");
    *used = i;
    return (uint32_t)v;
}

uint32_t tx_number(TxReader *r, const TxNode *n) {
    uint32_t used;
    uint32_t v = tx_to_number(r, n, n->text, &used);
    if (n->kind != TX_WORD || used != n->text.len) tx_fail(r, n, "a number is expected");
    return v;
}

uint32_t tx_take_number(TxReader *r, const TxNode *n, const char *key) {
    TxNode *c = tx_take_kind(r, n, key, TX_WORD);
    return c ? tx_number(r, c) : 0;
}

/* Up to `max` numbers with `sep` between them; how many there were. */
uint32_t tx_numbers(TxReader *r, const TxNode *n, char sep, uint32_t *out, uint32_t max) {
    StrView rest = n->text;
    for (uint32_t i = 0; i < max; i++) {
        uint32_t used;
        out[i] = tx_to_number(r, n, rest, &used);
        if (used == rest.len) return i + 1;
        if (rest.ptr[used] != sep || r->error) break;
        rest = sv_make(rest.ptr + used + 1, rest.len - used - 1);
    }
    tx_fail(r, n, "numbers with '%c' between them are expected", sep);
    return 0;
}

SrcLoc tx_take_loc(TxReader *r, const TxNode *n, const char *key) {
    SrcLoc loc = one_no_loc();
    TxNode *c = tx_take_kind(r, n, key, TX_WORD);
    uint32_t v[2] = {0, 0};
    if (c && tx_numbers(r, c, ':', v, 2) != 2) tx_fail(r, c, "line:column is expected");
    loc.line = v[0];
    loc.col = v[1];
    return loc;
}

uint32_t tx_child_count(const TxNode *n) {
    uint32_t count = 0;
    for (const TxNode *c = n->first; c; c = c->next) count++;
    return count;
}

uint32_t tx_find_word(TxReader *r, const TxNode *n, const char *const *words, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (words[i] && sv_eq_cstr(n->text, words[i])) return i;
    tx_fail(r, n, "`%.*s` is not known here", TX_SV(n->text));
    return 0;
}

/* ---- Types and declarations ---- */

/* One of the texts of ty.h, whole. `sig` is that of the declaration which substitutions are for. */
const void *tx_read_text(TxReader *r, const TxNode *n, TxAs what, const GenSig *sig) {
    if (!n) return NULL;
    if (n->kind != TX_STRING) {
        tx_fail(r, n, "a text in quotes is expected");
        return NULL;
    }
    const char *p = n->text.ptr, *why = "not understood";
    const void *result = NULL;
    switch (what) {
    case TX_AS_TY: result = ty_parse(r->cx, &p, r->sig, &why); break;
    case TX_AS_SIG: result = ty_parse_sig(r->cx, &p, &why); break;
    case TX_AS_SUBS: result = ty_parse_substs(r->cx, &p, sig, r->sig, &why); break;
    case TX_AS_CONF: result = ty_parse_conf(r->cx, &p, r->sig, &why); break;
    }
    if (!result) tx_fail(r, n, "\"%s\": %s", n->text.ptr, why ? why : "not understood");
    else if (*p) tx_fail(r, n, "\"%s\": text left over: %s", n->text.ptr, p);
    return result;
}

const Ty *tx_take_ty(TxReader *r, const TxNode *n, const char *key) { return tx_read_text(r, tx_take(n, key), TX_AS_TY, NULL); }
const Conf *tx_take_conf(TxReader *r, const TxNode *n, const char *key) {
    return tx_read_text(r, tx_take(n, key), TX_AS_CONF, NULL);
}

const Substs *tx_take_subs(TxReader *r, const TxNode *n, const Dcl *d) {
    TxNode *c = tx_take(n, "subs");
    if (!c || !d) return NULL;
    const GenSig *sig = NULL;
    if (!dcl_sig(r->cx, d, &sig) || !sig) tx_fail(r, c, "the declaration has no known generic signature");
    return r->error ? NULL : tx_read_text(r, c, TX_AS_SUBS, sig);
}

/* ---- Names: dcl_full_name backwards ---- */

static bool is_name_byte(char c) { return isalnum((unsigned char)c) || c == '_' || c == '$' || (unsigned char)c >= 0x80; }

/* Takes `part.` off the front. False if what is left is the last part; that may be an operator with dots in it. */
static bool split_part(StrView *s, StrView *part) {
    uint32_t i = 0;
    if (s->len && s->ptr[0] == '`') {
        for (i = 1; i < s->len && s->ptr[i] != '`'; i++) {}
        if (i < s->len) i++;
    } else {
        while (i < s->len && is_name_byte(s->ptr[i])) i++;
    }
    if (!i || i + 1 >= s->len || s->ptr[i] != '.') return false;
    *part = sv_make(s->ptr, i);
    *s = sv_make(s->ptr + i + 1, s->len - i - 1);
    return true;
}

static uint32_t accessor_word(StrView s) {
    uint32_t i = 0;
    while (i < DCL_ACC_COUNT && !sv_eq_cstr(s, tt_accessor_words[i])) i++;
    return i;
}

/* `last` in the type `path`, or in the module if that is empty. */
static const Dcl *find_in(OneCx *cx, const char *module, StrView path, StrView last, const char *type_text) {
    const char *type = one_printf(cx->arena, "%.*s", TX_SV(path)), *name = one_printf(cx->arena, "%.*s", TX_SV(last));
    const Dcl *d = dcl_find(cx, module, type, name, type_text);
    if (d || type_text) return d;
    return dcl_find_type(cx, module, one_printf(cx->arena, "%s%s%s", type, path.len ? "." : "", name));
}

/* `Box.n.get` and `Box.subscript(_:).get`: the storage first, then its accessor. */
static const Dcl *find_accessor(OneCx *cx, const char *module, StrView path, StrView last, const char *type_text) {
    uint32_t dot = last.len;
    while (dot && last.ptr[dot - 1] != '.') dot--;
    uint32_t acc = accessor_word(sv_make(last.ptr + dot, last.len - dot));
    if (acc == DCL_ACC_COUNT) return NULL;
    StrView storage = dot ? sv_make(last.ptr, dot - 1) : path;
    if (!dot) {
        uint32_t cut = path.len;
        while (cut && path.ptr[cut - 1] != '.') cut--;
        storage = sv_make(path.ptr + cut, path.len - cut);
        path = sv_make(path.ptr, cut ? cut - 1 : 0);
    }
    if (!storage.len) return NULL;
    const Dcl *d = dcl_find(cx, module, one_printf(cx->arena, "%.*s", TX_SV(path)),
                            one_printf(cx->arena, "%.*s", TX_SV(storage)), type_text);
    return d && (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) ? dcl_accessor(cx, d, (DclAcc)acc) : NULL;
}

const Dcl *tt_find_dcl(OneCx *cx, StrView full_name, const char *type_text) {
    StrView rest = full_name, module, part;
    OneText path = {cx->arena, NULL, 0, 0};
    one_text(&path, "%s", "");
    if (!split_part(&rest, &module)) return NULL;
    if (rest.len && rest.ptr[0] == '(') {               /* M.(Swift.Int).printed() */
        uint32_t end = 1;
        while (end < rest.len && rest.ptr[end] != ')') end++;
        if (end + 2 >= rest.len || rest.ptr[end + 1] != '.') return NULL;
        one_text_sv(&path, sv_make(rest.ptr + 1, end - 1));
        rest = sv_make(rest.ptr + end + 2, rest.len - end - 2);
    }
    while (split_part(&rest, &part)) one_text(&path, "%s%.*s", path.count ? "." : "", TX_SV(part));
    const char *mod = one_printf(cx->arena, "%.*s", TX_SV(module));
    StrView in = sv_make(path.items, path.count);
    const Dcl *d = find_in(cx, mod, in, rest, type_text);
    return d ? d : find_accessor(cx, mod, in, rest, type_text);
}

bool tx_is_local_name(StrView s) {
    StrView rest = s, part;
    return !split_part(&rest, &part);
}

/* Name and type, with a character between them that is in no name. */
static StrView outside_key(TxReader *r, const TxNode *n) {
    if (!n->overload.len) return n->text;
    uint32_t len = n->text.len + 1 + n->overload.len;
    char *key = one_alloc(r->cx->arena, len);
    memcpy(key, n->text.ptr, n->text.len);
    key[n->text.len] = '\n';
    memcpy(key + n->text.len + 1, n->overload.ptr, n->overload.len);
    return sv_make(key, len);
}

const Dcl *tx_read_dcl(TxReader *r, const TxNode *n) {
    if (!n || r->error) return NULL;
    if (n->kind != TX_REF) {
        tx_fail(r, n, "@\"name\" is expected");
        return NULL;
    }
    const Dcl *d = tt_names_get(&r->locals, n->text);
    if (d) return d;
    StrView key = outside_key(r, n);
    d = tt_names_get(&r->outside, key);
    if (d) return d;
    d = tt_find_dcl(r->cx, n->text, n->overload.len ? n->overload.ptr : NULL);
    if (!d) {
        const Dcl *other = n->overload.len ? tt_find_dcl(r->cx, n->text, NULL) : NULL;
        if (other) tx_fail(r, n, "%.*s has the type %s %s", TX_SV(n->text), ty_str(r->cx, dcl_type(r->cx, other)), dcl_why(r->cx, other));
        else tx_fail(r, n, "nothing, or more than one thing, is called %.*s", TX_SV(n->text));
    } else {
        *tt_names_at(&r->outside, key) = (void *)(uintptr_t)d;
    }
    return d;
}

const Dcl *tx_take_dcl(TxReader *r, const TxNode *n, const char *key) { return tx_read_dcl(r, tx_take(n, key)); }

void tx_enter_local(TxReader *r, const TxNode *n, StrView name, const Dcl *d) {
    void **slot = tt_names_at(&r->locals, name);
    if (*slot) tx_fail(r, n, "%.*s is declared twice; call the second one %.*s~2", TX_SV(name), TX_SV(name));
    *slot = (void *)(uintptr_t)d;
}

StrView tx_base_name(TxReader *r, StrView s) {
    uint32_t len = 0;
    if (s.len && s.ptr[0] == '`') {
        s = sv_make(s.ptr + 1, s.len - 1);
        while (len < s.len && s.ptr[len] != '`') len++;
    } else {
        while (len < s.len && s.ptr[len] != '~') len++;
    }
    return len == 1 && s.ptr[0] == '_' ? sv_empty() : arena_copy_sv(r->cx->module->arena, sv_make(s.ptr, len));
}

/* What the text says about a declaration it makes. */
Dcl tx_read_like(TxReader *r, const TxNode *n, const TxNode *name, DclKind kind) {
    Dcl like = {.kind = kind, .access = DCL_PRIVATE, .file = r->cx->file, .loc = {0, 0, n->line, n->col}};
    if (name->kind != TX_REF || !name->text.len) tx_fail(r, name, "@\"name\" is expected");
    like.name = tx_base_name(r, name->text);
    for (uint32_t i = 0; i < TT_DCL_FLAG_WORDS; i++)
        if (tt_dcl_flag_words[i] && tx_take_flag(n, tt_dcl_flag_words[i])) like.flags |= 1u << i;
    const TtBody *b = r->body;
    while (b && !b->decl) b = b->outer;
    like.parent = b ? b->decl : dcl_this_module(r->cx);
    return like;
}

const Dcl *tx_add_variable(TxReader *r, const TxNode *name, const Dcl *like, const Ty *type, const TyRefKind *ref) {
    DclIso iso = {.kind = DCL_ISO_NONE};
    if (!type) tx_fail(r, name, "a new name needs a type");
    if (r->error) return NULL;
    const Dcl *d = dcl_add_fact(r->cx, like, type, r->sig, NULL, 0, ref, iso);
    tx_enter_local(r, name, name->text, d);
    return d;
}

void tx_name_params(TxReader *r, const TxNode *n, const Dcl *const *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (params[i]) tx_enter_local(r, n, sv_from_cstr(tt_local_name(r->cx, &r->counts, params[i])), params[i]);
}

DclIso tx_read_iso(TxReader *r, const TxNode *n) {
    static const char *const words[] = {
        [DCL_ISO_NONE] = "none", [DCL_ISO_CALLER] = "caller", [DCL_ISO_SELF] = "self", [DCL_ISO_PARAM] = "param",
        [DCL_ISO_ERASED] = "erased", [DCL_ISO_UNKNOWN] = "unknown",
    };
    DclIso iso = {.kind = DCL_ISO_NONE};
    if (n->kind == TX_STRING) {
        iso.kind = DCL_ISO_GLOBAL_ACTOR;
        iso.actor = tx_read_text(r, n, TX_AS_TY, NULL);
    } else if (n->kind == TX_WORD && sv_starts_with_cstr(n->text, "param:")) {
        uint32_t used;
        iso.kind = DCL_ISO_PARAM;
        iso.param = tx_to_number(r, n, sv_make(n->text.ptr + 6, n->text.len - 6), &used);
        if (used != n->text.len - 6) tx_fail(r, n, "a number is expected");
    } else {
        iso.kind = (DclIsoKind)tx_find_word(r, n, words, sizeof words / sizeof *words);
    }
    return iso;
}

DclIso tx_take_iso(TxReader *r, const TxNode *n, const char *key, DclIso usual) {
    const TxNode *c = tx_take(n, key);
    return c ? tx_read_iso(r, c) : usual;
}

const Conf *const *tx_take_confs(TxReader *r, const TxNode *n, const char *key, uint32_t *count) {
    TxNode *group = tx_take_kind(r, n, key, TX_GROUP);
    *count = 0;
    if (!group) return NULL;
    const Conf **confs = ONE_NEW_N(r->cx->arena, const Conf *, tx_child_count(group) + 1);
    for (TxNode *c; (c = tx_positional(group));) confs[(*count)++] = tx_read_text(r, c, TX_AS_CONF, NULL);
    tx_finish(r, group);
    return confs;
}

/* Its type arguments belong to no declaration: as many parameters as there are types, without requirements. */
const Substs *tx_take_plain_subs(TxReader *r, const TxNode *n) {
    TxNode *c = tx_take_kind(r, n, "subs", TX_STRING);
    if (!c) return NULL;
    const char *p = c->text.ptr, *why = NULL;
    uint32_t count = 0, most = c->text.len + 1;
    const Ty **types = ONE_NEW_N(r->cx->arena, const Ty *, most);
    if (*p == '<') p++;
    while (count < most && !r->error) {
        types[count] = ty_parse(r->cx, &p, r->sig, &why);
        if (!types[count]) break;
        count++;
        if (*p != ',') break;
        p++;
        while (*p == ' ') p++;
    }
    if (!count || !types[count ? count - 1 : 0] || strcmp(p, ">") != 0) {
        tx_fail(r, c, "types between < and > are expected%s%s", why ? ": " : "", why ? why : "");
        return NULL;
    }
    return ty_substs_plain(r->cx, types, count);
}

/* ---- Items ---- */

TxNode *tx_read_item(TxReader *r, StrView word, uint32_t line, uint32_t col, bool block) {
    TxNode *n = ONE_NEW(r->cx->arena, TxNode);
    n->text = word;
    n->line = line;
    n->col = col;
    for (;;) {
        tx_skip_space(r);
        if (!block && (!*r->p || tx_column(r) == 1)) return r->error ? NULL : n;
        if (!*r->p) tx_fail(r, n, "%.*s has to end with { ... }", TX_SV(word));
        TxNode *c = r->error ? NULL : tx_read_node(r);
        if (!c) return NULL;
        append(n, c);
        if (block && c->kind == TX_GROUP && !c->key.len) return n;
    }
}

void tx_start_item(TxReader *r) {
    Arena *arena = r->cx->arena;
    r->funcs.count = 0;
    r->open_func = NULL;
    r->body = NULL;
    r->sig = NULL;
    r->clause = NULL;
    r->locals = r->counts = (TtNames){arena, NULL, 0, 0};
    r->holes = r->labels = (TtMap){arena, NULL, 0, 0};
}
