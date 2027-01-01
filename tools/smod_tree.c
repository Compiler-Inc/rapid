/* smod_tree.c: the content of a .swiftmodule file as text in which no number of the file is left, so that two files made
 * from the same sources can be compared line by line. Part of tools/smod_dump. */
#include "smod_file.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Tree {
    SmodFile *f;
    Arena *arena;
    const char **paths;                /* by declaration */
    uint8_t *seen;
    const char **types;                /* by type */
    uint32_t busy;
} Tree;

static const char *type_text(Tree *t, uint64_t id);
static const char *path(Tree *t, uint64_t id);
static void fields(Tree *t, OneText *out, const BitsRecord *r);

static uint64_t op(const BitsRecord *r, uint32_t i) { return r && i < r->count ? r->ops[i] : 0; }

static const char *ident(Tree *t, uint64_t id) {
    static const char *const special[] = {"", "<this>", "<c>", "<subscript>", "<init>", "<deinit>"};
    StrView s;
    if (id < SMOD_ID_FIRST) return special[id];
    if (!smod_identifier(t->f, id, &s)) return "<bad>";
    return arena_copy_cstr(t->arena, s.len ? s.ptr : "");
}

static const char *finish(OneText *o) { return o->items ? o->items : ""; }

static const char *context(Tree *t, uint64_t id) {
    int32_t n = (int32_t)(uint32_t)id;
    if (n >= 0) return n ? path(t, (uint64_t)n) : "";
    const SmodEntity *e = smod_entity(t->f, SMOD_K_CONTEXT, (uint64_t)-(int64_t)n);
    if (!e) return "<bad>";
    OneText o = {.arena = t->arena};
    one_text(&o, "{");
    if (e->records[0].code == SMOD_PATTERN_BINDING_INITIALIZER_CONTEXT) one_text(&o, "init %llu", (unsigned long long)op(&e->records[0], 1));
    else if (e->records[0].code == SMOD_DEFAULT_ARGUMENT_INITIALIZER_CONTEXT) one_text(&o, "default %llu", (unsigned long long)op(&e->records[0], 1));
    else one_text(&o, "%u", e->records[0].code);
    if (e->records[0].blob.len) one_text(&o, " '%.*s'", (int)e->records[0].blob.len, e->records[0].blob.ptr);
    one_text(&o, "}");
    return finish(&o);
}

/* `count` requirements; how many numbers they take. */
static uint32_t requirements(Tree *t, OneText *o, const uint64_t *v, uint32_t n, uint64_t count) {
    uint32_t i = 0;
    for (uint64_t k = 0; k < count && i + 2 < n; k++) {
        one_text(o, k ? ", " : " where ");
        const char *subject = type_text(t, v[i + 1]);
        switch (v[i]) {
            case 0: one_text(o, "%s ~ %s", subject, type_text(t, v[i + 2])); i += 3; break;
            case 1: one_text(o, "%s: %s", subject, type_text(t, v[i + 2])); i += 3; break;
            case 2: one_text(o, "%s == %s", subject, type_text(t, v[i + 2])); i += 3; break;
            case 3: one_text(o, "%s: class %s", subject, type_text(t, v[i + 2])); i += 3; break;
            case 4: one_text(o, "%s: layout %llu", type_text(t, v[i + 2]), (unsigned long long)v[i + 1]); i += 5; break;
            default: one_text(o, "?%llu", (unsigned long long)v[i]); return n;
        }
    }
    return i;
}

static const char *signature(Tree *t, uint64_t id) {
    const SmodEntity *e = smod_entity(t->f, SMOD_K_SIG, id);
    if (!e) return id ? "<bad>" : "";
    const BitsRecord *r = &e->records[0];
    OneText body = {.arena = t->arena}, o = {.arena = t->arena};
    uint32_t used = r->count ? requirements(t, &body, r->ops + 1, r->count - 1, r->ops[0]) : 0;
    one_text(&o, "<");
    for (uint32_t i = used + 1; i < r->count; i++) one_text(&o, "%s%s", i > used + 1 ? ", " : "", type_text(t, r->ops[i]));
    one_text(&o, "%s>", finish(&body));
    return finish(&o);
}

static const char *conformance(Tree *t, uint64_t id);

static const char *substitutions(Tree *t, uint64_t id) {
    const SmodEntity *e = smod_entity(t->f, SMOD_K_SUBS, id);
    if (!e) return id ? "<bad>" : "";
    const BitsRecord *r = &e->records[0];
    OneText o = {.arena = t->arena};
    uint64_t types = op(r, 1);
    one_text(&o, "[%s |", signature(t, op(r, 0)));
    for (uint32_t i = 2; i < r->count; i++) {
        one_text(&o, " %s", i - 2 < types ? type_text(t, r->ops[i]) : conformance(t, r->ops[i]));
        if (i - 1 == types) one_text(&o, " |");
    }
    one_text(&o, "]");
    return finish(&o);
}

static const char *conformance_entity(Tree *t, const SmodEntity *e) {
    if (!e) return "none";
    const BitsRecord *r = &e->records[0];
    OneText o = {.arena = t->arena};
    if (r->code == SMOD_NORMAL_PROTOCOL_CONFORMANCE) {
        one_text(&o, "(%s: %s)", context(t, op(r, 1)), path(t, op(r, 0)));
    } else {
        one_text(&o, "(%u", r->code);
        fields(t, &o, r);
        one_text(&o, ")");
    }
    return finish(&o);
}

static const char *conformance(Tree *t, uint64_t id) {
    static const SmodKind kinds[] = {SMOD_K_ABSTRACT, SMOD_K_CONF, SMOD_K_PACK};
    if (!id) return "none";
    if ((id & 3) == 3) return "<bad>";
    return conformance_entity(t, smod_entity(t->f, kinds[id & 3], id >> 2));
}

static const char *type_text(Tree *t, uint64_t id) {
    if (!id) return "none";
    if (id > t->f->tables[SMOD_K_TYPE].count) return "<bad>";
    if (t->types[id]) return t->types[id];
    const SmodEntity *e = smod_entity(t->f, SMOD_K_TYPE, id);
    if (!e) return "<bad>";
    if (t->busy > 60) return "<deep>";
    t->busy++;
    const BitsRecord *r = &e->records[0];
    OneText o = {.arena = t->arena};
    switch (r->code) {
        case SMOD_GENERIC_TYPE_PARAM_TYPE:
            one_text(&o, "$%llu_%llu", (unsigned long long)op(r, 2), (unsigned long long)op(r, 4));
            if (op(r, 0)) one_text(&o, "/kind%llu", (unsigned long long)op(r, 0));
            if (op(r, 3)) one_text(&o, "/weight");
            if (!op(r, 1)) one_text(&o, "%s%s", op(r, 5) ? "'" : "", ident(t, op(r, 5)));
            else one_text(&o, "!");
            if (op(r, 6)) one_text(&o, ":%s", type_text(t, op(r, 6)));
            break;
        case SMOD_DEPENDENT_MEMBER_TYPE: one_text(&o, "%s.[%s]", type_text(t, op(r, 0)), path(t, op(r, 1))); break;
        case SMOD_NOMINAL_TYPE:
            one_text(&o, "%s", path(t, op(r, 0)));
            if (op(r, 1)) one_text(&o, "{in %s}", type_text(t, op(r, 1)));
            break;
        case SMOD_BOUND_GENERIC_TYPE:
            one_text(&o, "%s", path(t, op(r, 0)));
            if (op(r, 1)) one_text(&o, "{in %s}", type_text(t, op(r, 1)));
            one_text(&o, "<");
            for (uint32_t i = 2; i < r->count; i++) one_text(&o, "%s%s", i > 2 ? ", " : "", type_text(t, r->ops[i]));
            one_text(&o, ">");
            break;
        case SMOD_OPTIONAL_TYPE: one_text(&o, "(%s)?", type_text(t, op(r, 0))); break;
        case SMOD_ARRAY_SLICE_TYPE: one_text(&o, "[%s]", type_text(t, op(r, 0))); break;
        case SMOD_DICTIONARY_TYPE: one_text(&o, "[%s : %s]", type_text(t, op(r, 0)), type_text(t, op(r, 1))); break;
        case SMOD_EXISTENTIAL_TYPE: one_text(&o, "any %s", type_text(t, op(r, 0))); break;
        case SMOD_TUPLE_TYPE:
            one_text(&o, "(");
            for (uint32_t i = 1; i < e->count; i++)
                one_text(&o, "%s%s: %s", i > 1 ? ", " : "", ident(t, op(&e->records[i], 0)), type_text(t, op(&e->records[i], 1)));
            one_text(&o, ")");
            break;
        case SMOD_FUNCTION_TYPE: case SMOD_GENERIC_FUNCTION_TYPE:
            one_text(&o, "((");
            for (uint32_t i = 1; i < e->count; i++) {
                if (i > 1) one_text(&o, ",");
                fields(t, &o, &e->records[i]);
            }
            one_text(&o, ") ->");
            fields(t, &o, r);
            one_text(&o, ")");
            break;
        default:
            one_text(&o, "<%u", r->code);
            for (uint32_t i = 0; i < e->count; i++) fields(t, &o, &e->records[i]);
            one_text(&o, ">");
    }
    t->busy--;
    return t->types[id] = finish(&o);
}

/* ---- Names of declarations ---- */

static uint32_t name_count(const BitsRecord *r, uint32_t field) { return (uint32_t)op(r, field); }

static void labels(Tree *t, OneText *o, const BitsRecord *r, uint32_t from, uint32_t count) {
    one_text(o, "(");
    for (uint32_t i = 0; i < count; i++) one_text(o, "%s:", ident(t, op(r, from + i))[0] ? ident(t, op(r, from + i)) : "_");
    one_text(o, ")");
}

static const char *xref(Tree *t, const SmodEntity *e) {
    OneText o = {.arena = t->arena};
    one_text(&o, "%s", ident(t, op(&e->records[0], 0)));
    for (uint32_t i = 1; i < e->count; i++) {
        const BitsRecord *r = &e->records[i];
        switch (r->code) {
            case SMOD_XREF_TYPE_PATH_PIECE:
                one_text(&o, ".%s", ident(t, op(r, 0)));
                if (op(r, 1)) one_text(&o, "#%s", ident(t, op(r, 1)));
                if (op(r, 2)) one_text(&o, "/ext");
                if (op(r, 3)) one_text(&o, "/c");
                break;
            case SMOD_XREF_VALUE_PATH_PIECE:
                one_text(&o, ".%s", ident(t, op(r, 1)));
                if (op(r, 2)) one_text(&o, "/ext");
                if (op(r, 3)) one_text(&o, "/c");
                if (op(r, 4)) one_text(&o, "/static");
                one_text(&o, "{%s}", type_text(t, op(r, 0)));
                break;
            case SMOD_XREF_EXTENSION_PATH_PIECE: one_text(&o, "(%s%s)", ident(t, op(r, 0)), signature(t, op(r, 1))); break;
            case SMOD_XREF_OPERATOR_OR_ACCESSOR_PATH_PIECE: one_text(&o, "@%s%llu", ident(t, op(r, 0)), (unsigned long long)op(r, 1)); break;
            case SMOD_XREF_GENERIC_PARAM_PATH_PIECE: one_text(&o, "<%llu_%llu>", (unsigned long long)op(r, 0), (unsigned long long)op(r, 1)); break;
            case SMOD_XREF_INITIALIZER_PATH_PIECE:
                one_text(&o, ".init/%llu%s%s{%s}", (unsigned long long)op(r, 3), op(r, 1) ? "/ext" : "", op(r, 2) ? "/c" : "", type_text(t, op(r, 0)));
                break;
            case SMOD_XREF_OPAQUE_RETURN_TYPE_PATH_PIECE: one_text(&o, ".opaque(%s)", ident(t, op(r, 0))); break;
            default: one_text(&o, ".?%u", r->code);
        }
    }
    return finish(&o);
}

/* The place of a field in the record, by its name in the table. */
static uint32_t place(const BitsRecord *r, const char *name) {
    const char *s = smod_fields(r->code);
    size_t n = strlen(name);
    for (uint32_t i = 0; s && *s; i++) {
        if (!strncmp(s, name, n) && s[n] == ':') return i;
        s += strcspn(s, " ");
        s += *s == ' ';
    }
    return UINT32_MAX;
}
static uint64_t field(const BitsRecord *r, const char *name) { return op(r, place(r, name)); }

static const char *path(Tree *t, uint64_t id) {
    if (!id) return "none";
    if (id > t->f->tables[SMOD_K_DECL].count) return "<bad>";
    if (t->paths[id]) return t->paths[id];
    const SmodEntity *e = smod_entity(t->f, SMOD_K_DECL, id);
    const BitsRecord *r = smod_main(e);
    if (!r) return "<bad>";
    if (r->code == SMOD_XREF) return t->paths[id] = xref(t, e);
    if (t->busy > 60) return "<deep>";
    t->busy++;
    OneText o = {.arena = t->arena};
    const BitsRecord *hidden = smod_find(e, SMOD_PRIVATE_DISCRIMINATOR);
    if (r->code == SMOD_ACCESSOR_DECL) {
        static const char *const kinds[] = {"get", "set", "willSet", "didSet", "address", "mutableAddress", "init", "read", "modify", "read2", "modify2"};
        uint64_t k = field(r, "kind");
        one_text(&o, "%s.%s", path(t, field(r, "storage")), k < 11 ? kinds[k] : "?");
    } else {
        uint32_t ctx = place(r, "ctx"), name = place(r, "name"), rest = place(r, "rest");
        if (ctx != UINT32_MAX && op(r, ctx)) one_text(&o, "%s.", context(t, op(r, ctx)));
        if (r->code == SMOD_EXTENSION_DECL) one_text(&o, "extension %s%s", path(t, field(r, "nominal")), signature(t, field(r, "env")));
        else if (r->code == SMOD_CONSTRUCTOR_DECL) { one_text(&o, "init"); labels(t, &o, r, rest, name_count(r, place(r, "names"))); }
        else if (r->code == SMOD_SUBSCRIPT_DECL) { one_text(&o, "subscript"); labels(t, &o, r, rest, name_count(r, place(r, "names"))); }
        else if (r->code == SMOD_DESTRUCTOR_DECL) one_text(&o, "deinit");
        else if (r->code == SMOD_FUNC_DECL || r->code == SMOD_ENUM_ELEMENT_DECL || r->code == SMOD_MACRO_DECL) {
            uint32_t n = name_count(r, place(r, "names"));
            one_text(&o, "%s", ident(t, op(r, rest)));
            if (n) labels(t, &o, r, rest + 1, n - 1);
        } else if (r->code == SMOD_PATTERN_BINDING_DECL) {
            one_text(&o, "binding");
            for (uint32_t i = 0; i < e->count; i++) {
                if (e->records[i].code != SMOD_NAMED_PATTERN) continue;
                const SmodEntity *var = smod_entity(t->f, SMOD_K_DECL, op(&e->records[i], 0));
                one_text(&o, " %s", ident(t, op(smod_main(var), 0)));
            }
        } else if (r->code == SMOD_OPAQUE_TYPE_DECL) one_text(&o, "opaque %s", path(t, field(r, "naming")));
        else if (name != UINT32_MAX) one_text(&o, "%s", ident(t, op(r, name)));
        else one_text(&o, "?%u", r->code);
    }
    if (hidden) one_text(&o, "#%s", ident(t, op(hidden, 0)));
    t->busy--;
    return t->paths[id] = finish(&o);
}

/* ---- Records ---- */

static void value(Tree *t, OneText *o, char kind, uint64_t v) {
    switch (kind) {
        case 'D': one_text(o, "%s", path(t, v)); break;
        case 'T': one_text(o, "%s", type_text(t, v)); break;
        case 'I': case 'M': one_text(o, "%s", ident(t, v)); break;
        case 'X': one_text(o, "%s", context(t, v)); break;
        case 'G': one_text(o, "%s", signature(t, v)); break;
        case 'S': one_text(o, "%s", substitutions(t, v)); break;
        case 'C': one_text(o, "%s", conformance(t, v)); break;
        case 'N': one_text(o, "%s", conformance(t, v << 2 | 1)); break;
        default: one_text(o, "%llu", (unsigned long long)v);
    }
}

static void rest_of(Tree *t, OneText *o, const BitsRecord *r, uint32_t i, const char *shape) {
#define IS(name) !strncmp(shape, name, sizeof name - 1) && (shape[sizeof name - 1] == ' ' || !shape[sizeof name - 1])
    uint32_t n = r->count;
    if (IS("nominal")) {
        uint64_t confs = field(r, "confs"), inherits = field(r, "inherits");
        one_text(o, " confs=%llu", (unsigned long long)confs);
        for (i += (uint32_t)confs; inherits && i < n; inherits--, i++)
            one_text(o, " inherits=%s/%llu", type_text(t, r->ops[i] >> 8), (unsigned long long)(r->ops[i] & 255));
    } else if (IS("names")) {
        uint64_t names = field(r, "names");
        i += names ? (uint32_t)names : 1;
    } else if (IS("labels")) {
        i += (uint32_t)field(r, "names");
    } else if (IS("var")) {
        i += (uint32_t)(field(r, "accessors") + field(r, "backing"));
    } else if (IS("subscript")) {
        i += (uint32_t)(field(r, "accessors") + field(r, "names"));
    } else if (IS("reqsig")) {
        i += requirements(t, o, r->ops + i + 1, n - i - 1, op(r, i)) + 1;
        for (; i + 1 < n; i += 2) one_text(o, " alias %s=%s", ident(t, r->ops[i]), type_text(t, r->ops[i + 1]));
    } else if (IS("conf")) {
        uint64_t types = field(r, "types"), values = field(r, "values"), confs = field(r, "reqconfs");
        for (; confs && i < n; confs--, i++) one_text(o, "\n        conf %s", conformance(t, r->ops[i]));
        for (; types && i + 2 < n; types--, i += 3)
            one_text(o, "\n        type %s = %s by %s", path(t, r->ops[i]), type_text(t, r->ops[i + 1]), path(t, r->ops[i + 2]));
        for (; values && i + 1 < n; values--, i += 4) {
            if (!r->ops[i + 1]) {
                one_text(o, "\n        value %s by none", path(t, r->ops[i]));
                i -= 2;
                continue;
            }
            if (i + 3 >= n) break;
            one_text(o, "\n        value %s by %s %s", path(t, r->ops[i]), path(t, r->ops[i + 1]), substitutions(t, r->ops[i + 2]));
            if (r->ops[i + 3]) one_text(o, " hop %llu", (unsigned long long)r->ops[i + 3]);
        }
    } else {
        for (; i < n; i++) one_text(o, " %llu", (unsigned long long)r->ops[i]);
    }
    if (i < n) one_text(o, " deps=");
    for (bool first = true; i < n; i++, first = false) one_text(o, "%s%s", first ? "" : "; ", type_text(t, r->ops[i]));
#undef IS
}

static void fields(Tree *t, OneText *o, const BitsRecord *r) {
    const char *s = smod_fields(r->code);
    if (!s) s = "rest:*n";
    for (uint32_t i = 0; *s; i++) {
        size_t n = strcspn(s, ":");
        const char *kind = s + n + 1;
        if (*kind == 'B') {
            if (r->blob.len) one_text(o, " %.*s='%.*s'", (int)n, s, (int)r->blob.len, r->blob.ptr);
        } else if (*kind == '*') {
            if (i < r->count) one_text(o, " %.*s=", (int)n, s);
            for (uint32_t k = i; k < r->count; k++) {
                if (k > i) one_text(o, ", ");
                value(t, o, kind[1], r->ops[k]);
            }
        } else if (*kind == '+') {
            rest_of(t, o, r, i, kind + 1);
        } else if (op(r, i)) {
            one_text(o, " %.*s=", (int)n, s);
            value(t, o, *kind, r->ops[i]);
        }
        s = kind + strcspn(kind, " ");
        s += *s == ' ';
    }
}

static void line(uint32_t depth, const char *s) {
    printf("%*s", (int)depth * 2, "");
    for (; *s; s++) {
        if (isprint((unsigned char)*s)) putchar(*s);
        else if (*s == '\n') printf("\n%*s", (int)depth * 2, "");
        else printf("\\x%02x", (unsigned char)*s);
    }
    putchar('\n');
}

static void declaration(Tree *t, uint64_t id, uint32_t depth);

static void each(Tree *t, const BitsRecord *r, uint32_t from, uint32_t count, uint32_t depth) {
    for (uint32_t i = from; i < from + count && i < r->count; i++) declaration(t, r->ops[i], depth);
}

static void declaration(Tree *t, uint64_t id, uint32_t depth) {
    const SmodEntity *e = smod_entity(t->f, SMOD_K_DECL, id);
    const BitsRecord *main = smod_main(e);
    if (!main) { line(depth, "<bad>"); return; }
    if (main->code == SMOD_XREF || t->seen[id]) { line(depth, path(t, id)); return; }
    t->seen[id] = 1;
    StrView name = bits_code_name(&t->f->bits, SMOD_BLOCK_DECLS, main->code);
    line(depth, one_printf(t->arena, "%.*s %s", (int)name.len, name.ptr, path(t, id)));
    for (uint32_t i = 0; i < e->count; i++) {
        const BitsRecord *r = &e->records[i];
        OneText o = {.arena = t->arena};
        uint32_t rest = place(r, "rest");
        if (r->code == SMOD_MEMBERS) {
            each(t, r, 0, r->count, depth + 2);
            continue;
        }
        if (r->code == SMOD_PARAMETERLIST) {
            line(depth + 1, "PARAMETERS");
            each(t, r, 0, r->count, depth + 2);
            continue;
        }
        name = bits_code_name(&t->f->bits, SMOD_BLOCK_DECLS, r->code);
        one_text(&o, "- %.*s", (int)name.len, name.ptr);
        fields(t, &o, r);
        line(depth + 1, finish(&o));
        if (r->code == SMOD_VAR_DECL) each(t, r, rest, (uint32_t)(field(r, "accessors") + field(r, "backing")), depth + 2);
        if (r->code == SMOD_SUBSCRIPT_DECL) each(t, r, rest + (uint32_t)field(r, "names"), (uint32_t)field(r, "accessors"), depth + 2);
        uint32_t opaque = place(r, "opaque");
        if (opaque != UINT32_MAX && r->code != SMOD_GENERIC_TYPE_PARAM_DECL && op(r, opaque)) declaration(t, op(r, opaque), depth + 2);
        uint32_t confs = place(r, "confs");
        for (uint64_t k = 0; confs != UINT32_MAX && k < op(r, confs); k++) {
            uint64_t c = op(r, rest + (uint32_t)k);
            const SmodEntity *ce = (c & 3) == 1 ? smod_entity(t->f, SMOD_K_CONF, c >> 2) : NULL;
            OneText text = {.arena = t->arena};
            one_text(&text, "CONFORMS");
            if (ce) {
                StrView kind = bits_code_name(&t->f->bits, SMOD_BLOCK_DECLS, ce->records[0].code);
                one_text(&text, " %.*s", (int)kind.len, kind.ptr);
                fields(t, &text, &ce->records[0]);
            } else {
                one_text(&text, " %s", conformance(t, c));
            }
            line(depth + 2, finish(&text));
        }
    }
}

bool smod_tree(const void *data, size_t size, Arena *arena, const char **why) {
    SmodFile f;
    if (!smod_open(&f, arena, data, size)) return *why = f.why, false;
    Tree t = {.f = &f, .arena = arena};
    t.paths = ONE_NEW_N(arena, const char *, f.tables[SMOD_K_DECL].count + 1);
    t.seen = ONE_NEW_N(arena, uint8_t, f.tables[SMOD_K_DECL].count + 1);
    t.types = ONE_NEW_N(arena, const char *, f.tables[SMOD_K_TYPE].count + 1);
    printf("module %.*s target %.*s%s%s package '%.*s'\n", (int)f.name.len, f.name.ptr, (int)f.target.len, f.target.ptr,
           f.testable ? " testable" : "", f.resilient ? " resilient" : "", (int)f.package.len, f.package.ptr);
    for (uint32_t i = 0; i < f.imports.count; i++) {
        const SmodImport *m = &f.imports.items[i];
        printf("import %u%s ", m->kind, m->scoped ? " scoped" : "");
        for (uint32_t k = 0; k < m->path.len; k++) putchar(m->path.ptr[k] ? m->path.ptr[k] : '.');
        putchar('\n');
    }
    for (uint32_t i = 0; i < f.links.count; i++)
        printf("link %u%s %.*s\n", f.links.items[i].kind, f.links.items[i].force ? " force" : "", (int)f.links.items[i].name.len, f.links.items[i].name.ptr);
    for (uint32_t i = 0; i < f.index[SMOD_I_ORDERED].count; i++) declaration(&t, f.index[SMOD_I_ORDERED].items[i], 0);
    /* Whatever nothing above leads to. */
    for (uint32_t i = 1; i <= f.tables[SMOD_K_DECL].count; i++) {
        if (t.seen[i]) continue;
        const BitsRecord *m = smod_main(smod_entity(&f, SMOD_K_DECL, i));
        if (m && m->code == SMOD_XREF) continue;
        line(0, "OTHER");
        declaration(&t, i, 1);
    }
    *why = f.why;
    return !f.why;
}
