/*
 * test_stock.c: every declaration of a program against the declaration dump of the stock compiler.
 *
 *     test_stock [-v] <programs> <dumps> [case ...]      e.g. tests/features ../stock/tests/features
 *
 * Both folders hold <group>/<case>/; the first <File>.swift, the second <File>.swift.json, made by tests/one/P03/dump.sh. Without
 * arguments it takes the small program in tests/one/P03/stock, so that every run of the unit tests checks something.
 *
 * A fact is right, not known, or wrong. Wrong ones fail the test, and so does a written declaration without a record.
 * Members that expansion makes (wrappers, macros, derived conformances, lazy storage) are counted apart: it does not run here.
 */
#include "prelude.h"
#include "json.h"
#include "stock_text.h"

#include <dirent.h>
#include <time.h>

typedef enum Fact {
    F_RECORD, F_ACCESS, F_FINAL, F_STATIC, F_LET, F_LAZY, F_OVERRIDE, F_OBJC, F_DYNAMIC, F_REQUIRED, F_CONVENIENCE,
    F_FAILABLE, F_IMPLICIT, F_TYPE, F_SIGNATURE, F_LABELS, F_DEFAULTS, F_STORAGE, F_ACCESSORS, F_SUPERCLASS, F_EXTENDED,
    F_ALIASED, F_COUNT
} Fact;
static const char *const fact_names[F_COUNT] = {
    "record", "access", "final", "static", "let", "lazy", "override", "@objc", "dynamic", "required", "convenience",
    "failable", "implicit", "type", "signature", "labels", "defaults", "storage", "accessors", "superclass",
    "extended type", "aliased type",
};
typedef struct Tally { uint32_t right, unknown, wrong; } Tally;

typedef struct Run {
    OneCx *cx;
    Tally facts[F_COUNT];
    uint32_t expanded, skipped_files, files, lines, local_types;
    bool verbose, script;
    const char *where;                   /* the file */
    double seconds;
} Run;

static const char *copied(Arena *arena, StrView s) { return arena_copy_bytes(arena, s.ptr, s.len); }

static bool ends_with(StrView s, const char *end) {
    const size_t n = strlen(end);
    return s.len >= n && !memcmp(s.ptr + s.len - n, end, n);
}

static const char *name_of(const Run *r, const Dcl *d) {
    return d ? dcl_full_name(r->cx, d) : "-";
}

static void judged(Run *r, Fact f, const Dcl *d, bool right, const char *got, const char *want) {
    if (right) {
        r->facts[f].right++;
        return;
    }
    if (r->facts[f].wrong++ < 12) {
        printf("%s: %s: %s\n    got  %s\n    want %s\n", r->where, fact_names[f], name_of(r, d), got, want);
    }
}
static void not_known(Run *r, Fact f, const Dcl *d) {
    r->facts[f].unknown++;
    if (r->verbose) printf("%s: %s: %s: not known: %s\n", r->where, fact_names[f], name_of(r, d), dcl_why(r->cx, d));
}
static void judge_flag(Run *r, Fact f, const Dcl *d, uint32_t flag, bool want) {
    const bool got = (d->flags & flag) != 0;
    judged(r, f, d, got == want, got ? "yes" : "no", want ? "yes" : "no");
}

/* ---- Texts of the dump ---- */

/* `<<opaque return type of ..>>.0` is `some` with us, and labels of parameters are not part of a type. */
static const char *plain_type(Arena *arena, StrView t) {
    char *out = one_alloc(arena, t.len + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < t.len;) {
        if (i + 1 < t.len && t.ptr[i] == '<' && t.ptr[i + 1] == '<') {
            uint32_t depth = 0;
            do {
                if (t.ptr[i] == '<' && t.ptr[i + 1] == '<') { depth++; i += 2; }
                else if (t.ptr[i] == '>' && t.ptr[i + 1] == '>') { depth--; i += 2; }
                else i++;
            } while (depth && i + 1 < t.len);
            while (i < t.len && (t.ptr[i] == '.' || (t.ptr[i] >= '0' && t.ptr[i] <= '9'))) i++;
            memcpy(out + n, "some", 4);
            n += 4;
            continue;
        }
        uint32_t end = i;
        while (end < t.len && (t.ptr[end] == '_' || (t.ptr[end] | 32) >= 'a' ? (t.ptr[end] | 32) <= 'z' || t.ptr[end] == '_'
                                                                             : t.ptr[end] >= '0' && t.ptr[end] <= '9')) end++;
        const bool starts = !n || out[n - 1] == '(' || (n > 1 && out[n - 1] == ' ' && out[n - 2] == ',');
        if (starts && end > i && end + 1 < t.len && t.ptr[end] == ':' && t.ptr[end + 1] == ' ') {
            i = end + 2;
            continue;
        }
        out[n++] = t.ptr[i++];
    }
    out[n] = '\0';
    return !strncmp(out, "weak ", 5) ? out + 5 : !strncmp(out, "unowned ", 8) ? out + 8 : out;
}

static const char *spelled(const Run *r, const Ty *t) {
    OneText text = {.arena = r->cx->arena};
    Speller s = {r->cx, &text};
    spell(&s, t);
    return text.items;
}

/* The type with what it is a member of in front, as the dump has it. */
static const char *whole_type(const Run *r, const Dcl *d, const Ty *t) {
    OneCx *cx = r->cx;
    OneText text = {.arena = cx->arena};
    Speller s = {cx, &text};
    const Dcl *type = dcl_nominal(cx, d);
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) {
        spell(&s, d->kind == DCL_PROTOCOL ? ty_param(cx, 0, 0, false) : t);
        return text.items;
    }
    const bool member = type && (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_DEINIT || d->kind == DCL_CASE);
    if (member) {
        const Ty *self = dcl_self_type(cx, d->parent);
        const bool meta = d->kind == DCL_INIT || d->kind == DCL_CASE || (d->flags & DCL_F_STATIC);
        const DclIso iso = dcl_isolation(cx, d);
        if (!self) return NULL;
        one_text(&text, "(");
        if (iso.kind == DCL_ISO_SELF && !meta) one_text(&text, "isolated ");
        if (d->flags & DCL_F_MUTATING) one_text(&text, "inout ");
        if (d->flags & DCL_F_CONSUMING) one_text(&text, "__owned ");

        spell(&s, self);
        one_text(&text, "%s) -> ", meta ? ".Type" : "");
    }
    if (d->kind == DCL_CASE && t->kind == TY_FUNC && !t->as.func.param_count) t = t->as.func.result;
    spell(&s, t);
    return text.items;
}

/* ---- One declaration ---- */

static const char *const access_names[] = {"private", "fileprivate", "internal", "package", "public", "open"};

static void judge_access(Run *r, const Dcl *d, const Json *j) {
    const char *want = copied(r->cx->arena, json_text(j, "access"));
    uint32_t k = 0;
    if (!*want) return;
    while (strcmp(access_names[k], want) != 0) k++;
    /* The dump has what is written; Dcl.access also counts what contains it, where private is that of the file. */
    if (d->parent->kind != DCL_MODULE && d->parent->access < k) k = d->parent->access;
    judged(r, F_ACCESS, d, d->access == k || (k <= DCL_FILEPRIVATE && d->access <= DCL_FILEPRIVATE), access_names[d->access], want);
}

static bool comparable(const char *text) {
    return !strstr(text, " #") && !strstr(text, "<null>") && !strstr(text, "ERROR");
}

static void judge_type(Run *r, const Dcl *d, const Json *j) {
    const StrView raw = json_text(j, "interface_type");
    if (!raw.len || d->kind == DCL_EXTENSION) return;
    const char *want = plain_type(r->cx->arena, raw);
    if (!comparable(want)) {
        r->local_types++;
        return;
    }
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC) {
        /* "M.Box<A>.Type": the metatype of what it declares */
        const char *end = strrchr(want, '.');
        if (end) want = copied(r->cx->arena, sv_make(want, (uint32_t)(end - want)));
        if (d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC) return;
    }
    const Ty *t = dcl_type(r->cx, d);
    if (!t || (t->flags & TY_HAS_UNKNOWN)) {
        not_known(r, F_TYPE, d);
        return;
    }
    const char *got = whole_type(r, d, t);
    if (!got) not_known(r, F_TYPE, d);
    else judged(r, F_TYPE, d, !strcmp(plain_type(r->cx->arena, sv_from_cstr(got)), want), got, want);
}

static const char *stock_sig(Run *r, const Json *sig) {
    OneText text = {.arena = r->cx->arena};
    one_text(&text, "<");
    for (const Json *p = json_items(sig, "generic_params"); p; p = p->next) {
        one_text_sv(&text, p->text);
        if (p->next) one_text(&text, ", ");
    }
    uint32_t copyable = 0, params = 0, bound = 0;
    for (const Json *p = json_items(sig, "generic_params"); p; p = p->next) params++;
    for (const Json *q = json_items(sig, "generic_reqs"); q; q = q->next) {
        const StrView kind = json_text(q, "kind"), proto = json_text(q, "protocol"), second = json_text(q, "second_type");
        const char *in_c = strstr(copied(text.arena, proto), "(pl)");                 /* "c:@M@M@objc(pl)Name" */
        const bool param = !memchr(json_text(q, "first_type").ptr, '.', json_text(q, "first_type").len);
        if (sv_eq_cstr(proto, "Swift.Copyable") || sv_eq_cstr(proto, "Swift.Escapable")) {
            copyable += param;
            continue;
        }
        /* The dump leaves out what the protocol, class or other type says already. */
        if (param && !strstr(text.items, one_printf(text.arena, "; %s: ", copied(text.arena, json_text(q, "first_type"))))) bound++;
        one_text(&text, "; ");
        one_text_sv(&text, json_text(q, "first_type"));
        one_text(&text, sv_eq_cstr(kind, "same_type") ? " == " : ": ");
        if (second.len) one_text_sv(&text, second);
        else if (in_c) one_text(&text, "%s.%s", dcl_module_abi_name(r->cx, dcl_this_module(r->cx)), in_c + 4);
        else if (proto.len) one_text_sv(&text, proto);
        else one_text_sv(&text, kind);
    }
    one_text(&text, "> %s", copyable < 2 * (params - (bound < params ? bound : params)) ? "inverses" : "");
    return text.items;
}

static const char *our_sig(Run *r, const GenSig *sig) {
    OneText text = {.arena = r->cx->arena};
    Speller s = {r->cx, &text};
    uint32_t n = 0;
    one_text(&text, "<");
    for (uint32_t depth = 0; depth < sig->depth_count; depth++) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; i++) {
            if (n++) one_text(&text, ", ");
            spell_param(&text, depth, i);
        }
    }
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *q = &sig->reqs[i];
        one_text(&text, "; ");
        spell(&s, q->subject);
        one_text(&text, q->kind == GEN_SAME_TYPE ? " == " : ": ");
        if (q->proto) spell_nominal(&s, q->proto, NULL, 0);
        else if (q->type) spell(&s, q->type);
        else one_text(&text, "layout");
    }
    uint32_t inverses = 0;
    for (uint32_t i = 0; i < sig->param_count; i++) inverses += sig->params[i].not_copyable + sig->params[i].not_escapable;
    one_text(&text, "> %s", inverses ? "inverses" : "");
    return text.items;
}

static void judge_sig(Run *r, const Dcl *d, const Json *j) {
    const Json *want = json_get(j, "generic_signature");
    const GenSig *sig;
    const bool has = dcl_is_type(d) || d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT;
    if (!has) return;
    if (!dcl_sig(r->cx, d, &sig)) {
        not_known(r, F_SIGNATURE, d);
        return;
    }
    const char *got = sig ? our_sig(r, sig) : "", *text = want ? stock_sig(r, want) : "";
    if (!comparable(text)) return;
    judged(r, F_SIGNATURE, d, !strcmp(got, text), got, text);
}

static void judge_params(Run *r, const Dcl *d, const Json *j) {
    const DclParam *params;
    uint32_t count, stock_count = 0;
    const Json *list = json_get(j, "params");
    if (!list) return;
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT && d->kind != DCL_CASE) return;
    if (!dcl_params(r->cx, d, &params, &count)) {
        not_known(r, F_LABELS, d);
        return;
    }
    OneText got = {.arena = r->cx->arena}, want = {.arena = r->cx->arena};
    OneText got_defaults = {.arena = r->cx->arena}, want_defaults = {.arena = r->cx->arena};
    for (const Json *p = json_items(list, "params"); p; p = p->next, stock_count++) {
        if (d->kind != DCL_CASE) one_text_sv(&want, json_text(json_get(json_get(p, "name"), "base_name"), "name"));
        one_text(&want, "%s:", json_true(p, "variadic") ? "..." : json_true(p, "autoclosure") ? "()" : "");
        one_text(&want_defaults, "%c", json_get(p, "default_arg") ? 'd' : '-');
    }
    one_text(&want, " ");
    for (const Json *a = json_items(json_get(j, "name"), "args"); a; a = a->next) {
        one_text_sv(&want, a->text);
        one_text(&want, ":");
    }
    for (uint32_t i = 0; i < count; i++) {
        if (d->kind != DCL_CASE) one_text_sv(&got, params[i].name);
        one_text(&got, "%s:", params[i].variadic ? "..." : params[i].autoclosure ? "()" : "");
        one_text(&got_defaults, "%c", params[i].def == DCL_DEF_NONE ? '-' : 'd');
    }
    one_text(&got, " ");
    for (uint32_t i = 0; i < count; i++) {
        one_text_sv(&got, params[i].label);
        one_text(&got, ":");
    }
    judged(r, F_LABELS, d, count == stock_count && !strcmp(got.items, want.items), got.items, want.items);
    /* an init that only traps has no defaults here: nobody can call it */
    if (count && !dcl_init_traps(d)) judged(r, F_DEFAULTS, d, !strcmp(got_defaults.items, want_defaults.items), got_defaults.items, want_defaults.items);
}

static const struct { const char *key; DclAcc which; } accessor_keys[] = {
    {"get", DCL_GET}, {"set", DCL_SET}, {"_modify", DCL_MODIFY}, {"_read", DCL_READ}, {"modify", DCL_MODIFY},
    {"read", DCL_READ}, {"willSet", DCL_WILL_SET}, {"didSet", DCL_DID_SET}, {"init", DCL_INIT_ACC},
};

static void judge_storage(Run *r, const Dcl *d, const Json *j) {
    const StrView read = json_text(j, "readImpl"), write = json_text(j, "writeImpl");
    DclStorage s;
    if (!read.len || (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT)) return;
    if (!dcl_storage(r->cx, d, &s)) {
        not_known(r, F_STORAGE, d);
        return;
    }
    uint32_t written = 0;
    for (const Json *a = json_items(j, "accessors"); a; a = a->next) {
        if (json_true(a, "implicit")) continue;
        for (size_t k = 0; k < sizeof accessor_keys / sizeof *accessor_keys; k++) {
            if (json_true(a, accessor_keys[k].key)) written |= 1u << accessor_keys[k].which;
        }
    }
    judged(r, F_ACCESSORS, d, s.written == written, one_printf(r->cx->arena, "%#x", s.written),
           one_printf(r->cx->arena, "%#x", written));
    const bool in_protocol = d->parent->kind == DCL_PROTOCOL;
    const char *got = one_printf(r->cx->arena, "%s%s%s", s.stored ? "stored" : "computed", s.settable ? " settable" : "",
                                 s.observed ? " observed" : "");
    const bool observed = write.len > 15 && ends_with(write, "with_observers");
    const char *want = one_printf(r->cx->arena, "%s%s%s", !in_protocol && sv_starts_with_cstr(read, "stored") ? "stored" : "computed",
                                  write.len ? " settable" : "", observed ? " observed" : "");
    judged(r, F_STORAGE, d, !strcmp(got, want), got, want);
}

static void judge_type_decl(Run *r, const Dcl *d, const Json *j) {
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
        const Ty *super;
        const StrView want = json_text(json_get(j, "inherits"), "superclass_type");
        if (!dcl_superclass(r->cx, d, &super)) not_known(r, F_SUPERCLASS, d);
        else {
            const char *got = super ? spelled(r, super) : "";
            judged(r, F_SUPERCLASS, d, sv_eq_cstr(want, got), got, copied(r->cx->arena, want));
        }
    }
    if (d->kind == DCL_TYPEALIAS) {
        const char *want = plain_type(r->cx->arena, json_text(j, "type"));
        const Ty *t = dcl_type(r->cx, d);
        if (!*want || !comparable(want)) return;
        if (!t || (t->flags & TY_HAS_UNKNOWN)) not_known(r, F_ALIASED, d);
        else judged(r, F_ALIASED, d, !strcmp(plain_type(r->cx->arena, sv_from_cstr(spelled(r, t))), want), spelled(r, t), want);
    }
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(r->cx, d);
        const char *want = copied(r->cx->arena, json_text(j, "extended_type"));
        if (!type) {
            not_known(r, F_EXTENDED, d);
            return;
        }
        OneText text = {.arena = r->cx->arena};
        Speller s = {r->cx, &text};
        spell_nominal(&s, type, NULL, 0);
        judged(r, F_EXTENDED, d, !strncmp(text.items, want, text.count) || strchr("[(", *want), text.items, want);
    }
}

/* Derived for an enum with a raw type, for CodingKey and for Decodable. */
static bool is_derived(const Json *j) {
    const Json *args = json_items(json_get(j, "name"), "args");
    if (!sv_eq_cstr(json_text(j, "_kind"), "constructor_decl")) return true;
    if (!args || args->next) return false;
    return sv_eq_cstr(args->text, "rawValue") || sv_eq_cstr(args->text, "stringValue") || sv_eq_cstr(args->text, "intValue") ||
           sv_eq_cstr(args->text, "from");
}

static bool has_objc_members(const Run *r, const Dcl *d) {
    const Ty *super = NULL;
    for (const Dcl *c = dcl_nominal(r->cx, d); c && !c->image; c = super ? ty_decl(super) : NULL) {
        if (dcl_has_attr(dcl_attrs(c), "@objcMembers")) return true;
        if (!dcl_superclass(r->cx, c, &super)) return false;
    }
    return false;
}

static void judge_flags(Run *r, const Dcl *d, const Json *j) {
    const bool value = d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT || d->kind == DCL_FUNC;
    const bool in_class = dcl_nominal(r->cx, d) && dcl_nominal(r->cx, d)->kind == DCL_CLASS;
    judge_flag(r, F_IMPLICIT, d, DCL_F_IMPLICIT, json_true(j, "implicit"));
    /* Of a `let` and a member of an extension the dump does not say that nothing can override it. */
    const bool untold = (d->flags & DCL_F_LET) || (d->parent->kind == DCL_EXTENSION && !json_true(j, "final"));
    if (in_class && (value || d->kind == DCL_CLASS) && !untold) judge_flag(r, F_FINAL, d, DCL_F_FINAL, json_true(j, "final"));
    if (value) judge_flag(r, F_STATIC, d, DCL_F_STATIC, json_true(j, "static"));
    if (d->kind == DCL_VAR) {
        judge_flag(r, F_LET, d, DCL_F_LET, json_true(j, "let"));
        judge_flag(r, F_LAZY, d, DCL_F_LAZY, json_true(j, "lazy"));
    }
    if (in_class && (value || d->kind == DCL_INIT)) {
        if (!is_derived(j) || d->kind != DCL_INIT) judge_flag(r, F_OVERRIDE, d, DCL_F_OVERRIDE, json_get(j, "override") != NULL);
        /* What @objcMembers does is worked out only after the dump. */
        const bool late = has_objc_members(r, d) && !json_get(j, "@objc");
        if (!late) judge_flag(r, F_OBJC, d, DCL_F_OBJC, json_get(j, "@objc") != NULL);
        judge_flag(r, F_DYNAMIC, d, DCL_F_DYNAMIC, json_true(j, "dynamic"));
    }
    if (d->kind == DCL_INIT) {
        judge_flag(r, F_REQUIRED, d, DCL_F_REQUIRED, json_true(j, "required"));
        if (in_class) judge_flag(r, F_CONVENIENCE, d, DCL_F_CONVENIENCE, json_true(j, "convenience"));
        judge_flag(r, F_FAILABLE, d, DCL_F_FAILABLE, json_get(j, "failable") != NULL);
    }
}

static void judge(Run *r, const Dcl *d, const Json *j) {
    r->facts[F_RECORD].right++;
    judge_access(r, d, j);
    judge_flags(r, d, j);
    judge_type(r, d, j);
    judge_sig(r, d, j);
    judge_params(r, d, j);
    judge_storage(r, d, j);
    judge_type_decl(r, d, j);
}

/* ---- Matching ---- */

static bool kind_matches(const Json *j, const Dcl *d) {
    static const struct { const char *stock; DclKind kind; } kinds[] = {
        {"struct_decl", DCL_STRUCT}, {"enum_decl", DCL_ENUM}, {"class_decl", DCL_CLASS}, {"protocol", DCL_PROTOCOL},
        {"extension_decl", DCL_EXTENSION}, {"typealias", DCL_TYPEALIAS}, {"associated_type_decl", DCL_ASSOC},
        {"func_decl", DCL_FUNC}, {"constructor_decl", DCL_INIT}, {"destructor_decl", DCL_DEINIT}, {"var_decl", DCL_VAR},
        {"subscript_decl", DCL_SUBSCRIPT}, {"enum_element_decl", DCL_CASE}, {"infix_operator_decl", DCL_OPERATOR},
        {"prefix_operator_decl", DCL_OPERATOR}, {"postfix_operator_decl", DCL_OPERATOR},
        {"precedence_group_decl", DCL_PRECEDENCE}, {"macro_decl", DCL_MACRO},
    };
    const StrView kind = json_text(j, "_kind");
    if (json_true(j, "actor")) return d->kind == DCL_ACTOR;
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        if (sv_eq_cstr(kind, kinds[i].stock)) return d->kind == kinds[i].kind;
    }
    return false;
}

static bool is_declaration(const Json *j) {
    static const char *const others[] = {"import_decl", "pattern_binding_decl", "top_level_code_decl", "enum_case_decl",
                                         "macro_expansion_decl"};
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        if (sv_eq_cstr(json_text(j, "_kind"), others[i])) return false;
    }
    return true;
}

static StrView stock_name(const Json *j) {
    const Json *name = json_get(j, "name");
    return name && name->kind == JSON_STRING ? name->text : json_text(json_get(name, "base_name"), "name");
}

static bool same_labels(Run *r, const Json *j, const Dcl *d) {
    const DclParam *params;
    uint32_t count, i = 0;
    if (d->kind != DCL_INIT) return true;
    if (!dcl_params(r->cx, d, &params, &count)) return !json_true(j, "implicit") || !is_derived(j);
    for (const Json *a = json_items(json_get(j, "name"), "args"); a; a = a->next, i++) {
        if (i >= count || !sv_eq(a->text, params[i].label)) return false;
    }
    return i == count;
}

static bool matches(Run *r, const Json *j, const Dcl *d) {
    if (!kind_matches(j, d) || json_true(j, "implicit") != ((d->flags & DCL_F_IMPLICIT) != 0)) return false;
    if (d->kind == DCL_EXTENSION) return true;
    if (d->kind != DCL_INIT && d->kind != DCL_DEINIT && d->kind != DCL_SUBSCRIPT && !sv_eq(stock_name(j), d->name)) return false;
    return same_labels(r, j, d);
}

typedef struct Matcher { DclList ours; bool *used; } Matcher;

static void compare_members(Run *r, const Dcl *d, const Json *j);

static void compare_one(Run *r, Matcher *m, const Json *j) {
    for (uint32_t i = 0; i < m->ours.count; i++) {
        const Dcl *d = m->ours.items[i];
        if (m->used[i] || !matches(r, j, d)) continue;
        m->used[i] = true;
        judge(r, d, j);
        if (json_get(j, "members")) compare_members(r, d, j);
        return;
    }
    if (json_true(j, "implicit") && is_derived(j)) {
        r->expanded++;
        return;
    }
    const StrView kind = json_text(j, "_kind"), name = stock_name(j);
    if (r->facts[F_RECORD].wrong++ < 12) {
        printf("%s: no record: %.*s%s %.*s %s\n", r->where, (int)kind.len, kind.ptr, json_true(j, "implicit") ? " (implicit)" : "",
               (int)name.len, name.ptr, copied(r->cx->arena, json_text(j, "interface_type")));
    }
}

static void compare_list(Run *r, DclList ours, const Json *first, const Dcl *around) {
    Matcher m = {ours, one_alloc(r->cx->arena, ours.count + 1)};
    for (const Json *j = first; j; j = j->next) {
        if (is_declaration(j)) compare_one(r, &m, j);
    }
    for (uint32_t i = 0; i < ours.count; i++) {
        if (m.used[i]) continue;
        if (r->facts[F_RECORD].wrong++ < 12) printf("%s: only we have %s in %s\n", r->where, name_of(r, ours.items[i]), name_of(r, around));
    }
}

static void compare_members(Run *r, const Dcl *d, const Json *j) {
    DclList ours;
    if (dcl_members(r->cx, d, &ours)) compare_list(r, ours, json_items(j, "members"), d);
    else not_known(r, F_RECORD, d);
}

/* ---- One program ---- */

typedef struct Paths { ONE_VEC(char *) items; } Paths;

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void list_folder(Arena *arena, const char *path, const char *suffix, Paths *out) {
    DIR *dir = opendir(path);
    if (!dir) return;
    for (struct dirent *e; (e = readdir(dir));) {
        const StrView name = sv_from_cstr(e->d_name);
        if (name.ptr[0] != '.' && ends_with(name, suffix)) *ONE_PUSH(arena, &out->items) = arena_copy_cstr(arena, e->d_name);
    }
    closedir(dir);
    if (out->items.count) qsort(out->items.items, out->items.count, sizeof(char *), by_text);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static bool enter(Run *r, OneFile *files, uint32_t count) {
    OneCx *cx = r->cx;
    bool ok = true;
    cx->module->files = files;
    cx->module->file_count = count;
    for (uint32_t i = 0; i < count; i++) ok &= dcl_add_names(cx, files[i].source, i);
    for (uint32_t i = 0; i < count; i++) ok &= dcl_add_members(cx, files[i].source, i);
    return ok;
}

/* False: the program cannot be compared (conditional compilation, no dump). */
static bool compare_case(Run *r, const char *program, const char *dump) {
    OneCx *cx = r->cx = one_test_cx("M");
    Arena *arena = cx->module->arena;
    Paths names = {0};
    bool ok = add_prelude(cx), script = false;
    list_folder(arena, program, ".swift", &names);
    const uint32_t count = names.items.count;
    OneFile *files = ONE_NEW_N(arena, OneFile, count + 1);
    const Json **dumps = ONE_NEW_N(arena, const Json *, count + 1);
    uint32_t lines = 0;
    for (uint32_t i = 0; i < count && ok; i++) {
        size_t size = 0, dump_size = 0;
        const char *name = names.items.items[i];
        char *text = read_text(one_printf(arena, "%s/%s", program, name), &size);
        char *json = read_text(one_printf(arena, "%s/%s.json", dump, name), &dump_size);
        ok = text && json && !strstr(text, "\n#if") && !strstr(text, " #if");
        if (ok) {
            for (size_t k = 0; k < size; k++) lines += text[k] == '\n';
            files[i].path = one_printf(arena, "%s/%s", program, name);
            files[i].source = parse_text(cx, text, size);
            dumps[i] = json_read(arena, arena_copy_bytes(arena, json, dump_size), dump_size);
            ok = files[i].source && dumps[i];
            script |= !strcmp(name, "main.swift");
        }
        free(text);
        free(json);
    }
    ((OneOptions *)(uintptr_t)cx->options)->parse_as_library = !script;
    if (ok && count) {
        const double start = now();
        if (!enter(r, files, count)) printf("%s: not entered: %s\n", program, dcl_why(cx, dcl_this_module(cx)));
        dcl_infer_all(cx);
        r->seconds += now() - start;
        r->files += count;
        r->lines += lines;
        for (uint32_t i = 0; i < count; i++) {
            DclList top;
            r->where = files[i].path;
            if (dcl_top_level(cx, i, &top)) compare_list(r, top, json_items(dumps[i], "items"), dcl_this_module(cx));
            else printf("%s: the top level is not known\n", r->where);
        }

    }
    one_test_cx_free(cx);
    r->cx = NULL;
    return ok && count;
}

static int report(const Run *r, uint32_t cases, uint32_t skipped) {
    printf("%-14s %8s %8s %8s\n", "fact", "right", "unknown", "wrong");
    for (Fact f = 0; f < F_COUNT; f++) {
        const Tally *t = &r->facts[f];
        printf("%-14s %8u %8u %8u\n", fact_names[f], t->right, t->unknown, t->wrong);
        checks_run += t->right + t->wrong;
        checks_failed += t->wrong;
    }
    printf("%u programs, %u not compared, %u files, %u lines, %.1f ms entering; %u members left to expansion, %u types with local ones not compared\n",
           cases, skipped, r->files, r->lines, r->seconds * 1000, r->expanded, r->local_types);
    return check_done("declarations against the stock dump");
}

int main(int argc, char **argv) {
    static Run r;
    uint32_t cases = 0, skipped = 0;
    int at = 1;
    if (at < argc && !strcmp(argv[at], "-v")) r.verbose = at++ > 0;
    if (at >= argc) {
        cases = 1;
        skipped = !compare_case(&r, "tests/one/P03/stock", "tests/one/P03/stock");
        return report(&r, cases, skipped);
    }
    if (at + 1 >= argc) return 2;
    const char *programs = argv[at], *dumps = argv[at + 1];
    Arena arena;
    arena_init(&arena, 0);
    Paths groups = {0};
    list_folder(&arena, programs, "", &groups);
    for (uint32_t g = 0; g < groups.items.count; g++) {
        const char *group = one_printf(&arena, "%s/%s", programs, groups.items.items[g]);
        Paths each = {0};
        list_folder(&arena, group, "", &each);
        for (uint32_t c = 0; c < each.items.count; c++) {
            const char *name = one_printf(&arena, "%s/%s", groups.items.items[g], each.items.items[c]);
            bool wanted = at + 2 >= argc;
            for (int a = at + 2; a < argc; a++) wanted |= strstr(name, argv[a]) != NULL;
            if (!wanted) continue;
            cases++;
            skipped += !compare_case(&r, one_printf(&arena, "%s/%s", programs, name), one_printf(&arena, "%s/%s", dumps, name));
        }
    }
    arena_free(&arena);
    return report(&r, cases, skipped);
}
