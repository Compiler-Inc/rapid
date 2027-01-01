/* The macros of the AppIntents library: `@UnionValue`, and `@AppIntent` and `@AppEntity` with traits.
 *
 * What these write follows from the declaration alone. The forms with `schema:` (and `@AppEnum`, `@AssistantIntent`,
 * `@AssistantEntity`, `@AssistantEnum`, which have no other) do not: a table inside of the plug-in says which protocols
 * a schema adds, since which system versions, and which properties become parameters. The declarations of the schemas
 * in the library do not say it either: one that is declared for an older system may expand for a newer one only. They
 * are refused.
 *
 * Uses for which the reference compiler's expansion is known not to compile are refused as well. A case in a `#if` is
 * one of them, unless the condition is false: the macro does not see it. */

#include "desugar_macro.h"
#include <string.h>

static bool among(StrView s, const char *const *names, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(s, names[i])) return true;
    }
    return false;
}
#define AMONG(s, names) among(s, names, (uint32_t)(sizeof(names) / sizeof((names)[0])))

/* Parses declarations of file scope and keeps them for the end of the file. */
static bool add_to_file(Mac *m, const Text *t, SrcLoc loc) {
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, t, loc, &decls, &count)) return false;
    for (uint32_t i = 0; i < count; i++) ds_push(m->c, &m->added, decls[i]);
    return true;
}

static bool is_available(const AstAttr *a) { return sv_eq_cstr(a->name, "@available") && a->has_args; }

/* The attributes `@available` as they are written; returns how many. */
static uint32_t put_available(Text *t, const AstDecl *d) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (!is_available(&d->attrs.items[i])) continue;
        mac_put(t, "@available%v\n", d->attrs.items[i].raw_args);
        n++;
    }
    return n;
}

/* A private type in a type cannot be named at file scope, where the extensions are. */
static bool is_hidden(const AstDecl *d, const DsScope *scope) {
    for (; scope; d = scope->decl, scope = scope->parent) {
        if (d && (d->mods & MOD_PRIVATE)) return true;
    }
    return false;
}

/* ---- Since when the cases of a union value are there ----
 *
 * The library has them since version 27.0 of each system. The macro raises that to what the enum's own short attributes
 * say, as in `@available(macOS 28, *)`, repeats those for `*`, and lists what is unavailable at the end by name.
 * It does not look at the long form, `introduced:`. */

enum { SYSTEMS = 5 };
static const char *const k_systems[SYSTEMS] = { "macOS", "iOS", "watchOS", "tvOS", "visionOS" };

typedef struct Since {
    uint32_t major[SYSTEMS], minor[SYSTEMS];
    DsVec unavailable;      /* StrView *, sorted, each once */
} Since;

static StrView trim(StrView s) {
    while (s.len > 0 && strchr(" \t\r\n", s.ptr[0])) s = sv_make(s.ptr + 1, s.len - 1);
    while (s.len > 0 && strchr(" \t\r\n", s.ptr[s.len - 1])) s.len--;
    return s;
}

/* Takes the text up to the next comma that is not in a string from the front of *rest. */
static StrView next_part(StrView *rest) {
    bool quoted = false;
    size_t i = 0;
    for (; i < rest->len; i++) {
        const char ch = rest->ptr[i];
        if (quoted && ch == '\\') i++;
        else if (ch == '"') quoted = !quoted;
        else if (ch == ',' && !quoted) break;
    }
    if (i > rest->len) i = rest->len;
    const StrView part = trim(sv_make(rest->ptr, i));
    *rest = i < rest->len ? sv_make(rest->ptr + i + 1, rest->len - i - 1) : sv_empty();
    return part;
}

static bool take_number(StrView *s, uint32_t *n) {
    size_t i = 0;
    *n = 0;
    for (; i < s->len && s->ptr[i] >= '0' && s->ptr[i] <= '9'; i++) {
        if (*n > 100000) return false;
        *n = *n * 10 + (uint32_t)(s->ptr[i] - '0');
    }
    *s = sv_make(s->ptr + i, s->len - i);
    return i > 0;
}

/* `28`, `28.1` or `28.1.2`, whose last number the macro leaves out. */
static bool read_version(StrView s, uint32_t *major, uint32_t *minor) {
    uint32_t patch;
    *minor = 0;
    if (!take_number(&s, major)) return false;
    uint32_t *const more[] = { minor, &patch };
    for (uint32_t i = 0; i < 2 && s.len > 0; i++) {
        if (s.ptr[0] != '.') return false;
        s = sv_make(s.ptr + 1, s.len - 1);
        if (!take_number(&s, more[i])) return false;
    }
    return s.len == 0;
}

static int compare_names(StrView a, StrView b) {
    const int order = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    return order != 0 ? order : (a.len > b.len) - (a.len < b.len);
}

static void add_unavailable(Mac *m, Since *s, StrView name) {
    uint32_t at = 0;
    while (at < s->unavailable.count && compare_names(*(const StrView *)s->unavailable.items[at], name) < 0) at++;
    if (at < s->unavailable.count && sv_eq(*(const StrView *)s->unavailable.items[at], name)) return;
    StrView *item = ARENA_ALLOC(m->c->arena, StrView);
    *item = name;
    ds_push(m->c, &s->unavailable, item);
    for (uint32_t i = s->unavailable.count - 1; i > at; i--) s->unavailable.items[i] = s->unavailable.items[i - 1];
    s->unavailable.items[at] = item;
}

/* `macOS 28` */
static bool raise_version(Since *s, StrView part) {
    size_t end = 0;
    while (end < part.len && !strchr(" \t\r\n", part.ptr[end])) end++;
    const StrView name = sv_make(part.ptr, end);
    for (uint32_t i = 0; i < SYSTEMS; i++) {
        uint32_t major, minor;
        if (!sv_eq_cstr(name, k_systems[i])) continue;
        if (!read_version(trim(sv_make(part.ptr + end, part.len - end)), &major, &minor)) return false;
        if (major > s->major[i] || (major == s->major[i] && minor > s->minor[i])) {
            s->major[i] = major;
            s->minor[i] = minor;
        }
    }
    return true;
}

/* What one attribute says; one for `*` goes to `t`. False if it is written in a way that is not read here. */
static bool read_available(Mac *m, Since *s, const AstAttr *a, Text *t) {
    const StrView text = trim(a->raw_args);
    if (text.len < 2 || text.ptr[0] != '(' || text.ptr[text.len - 1] != ')') return false;
    for (size_t i = 0; i + 1 < text.len; i++) {
        if (text.ptr[i] == '/' && (text.ptr[i + 1] == '/' || text.ptr[i + 1] == '*')) return false; /* a comment */
        if (text.ptr[i] == '#' || memcmp(text.ptr + i, "\"\"", 2) == 0) return false; /* unusual strings */
    }
    StrView parts[16], rest = sv_make(text.ptr + 1, text.len - 2);
    uint32_t count = 0;
    bool unavailable = false;
    while (rest.len > 0) {
        if (count == sizeof(parts) / sizeof(parts[0])) return false;
        parts[count] = next_part(&rest);
        unavailable |= count > 0 && sv_eq_cstr(parts[count], "unavailable");
        count++;
    }
    if (count == 0) return false;
    const bool is_all = sv_eq_cstr(parts[0], "*");
    if (is_all) mac_put(t, "@available%v ", a->raw_args);
    if (unavailable) add_unavailable(m, s, parts[0]);
    if (is_all || unavailable || !sv_eq_cstr(parts[count - 1], "*")) return true;
    for (uint32_t i = 0; i + 1 < count; i++) {
        if (!raise_version(s, parts[i])) return false;
    }
    return true;
}

static bool put_since(Mac *m, Text *t, const AstDecl *d) {
    Since s = {0};
    for (uint32_t i = 0; i < SYSTEMS; i++) s.major[i] = 27;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        if (is_available(a) && !read_available(m, &s, a, t)) {
            return mac_refuse(m, a->loc, "'@UnionValue' with an '@available' that is written in an unusual way");
        }
    }
    for (uint32_t i = 0; i < SYSTEMS; i++) {
        bool gone = false;
        for (uint32_t k = 0; k < s.unavailable.count; k++) {
            gone |= sv_eq_cstr(*(const StrView *)s.unavailable.items[k], k_systems[i]);
        }
        if (!gone) mac_put(t, "@available(%s %d.%d, *) ", k_systems[i], s.major[i], s.minor[i]);
    }
    for (uint32_t k = 0; k < s.unavailable.count; k++) {
        mac_put(t, "@available(%v, unavailable) ", *(const StrView *)s.unavailable.items[k]);
    }
    return true;
}

/* ---- @UnionValue ---- */

typedef struct UnionCase {
    const AstIdent *name;
    StrView label;
    AstType *type;
    const char *resolver;   /* the name of the type that makes the case from its value */
} UnionCase;

static DsWalk move_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    (*slot)->loc = *(const SrcLoc *)ctx;
    if ((*slot)->kind == TYPE_NAMED) (*slot)->as.named.name.loc = (*slot)->loc;
    return DS_GO;
}

/* False for `Module::Name`, which the tree has like `Module.Name`, and if there is anything around the dot. */
static bool is_after_dot(const AstType *base, const AstIdent *name) {
    const bool is_self = base->kind == TYPE_SELF;
    const uint32_t start = is_self ? base->loc.offset : base->as.named.name.loc.offset;
    return name->loc.offset == start + (uint32_t)(is_self ? strlen("Self") : base->as.named.name.name.len) + 1;
}

/* The type with one place for all of it: gaps between the parts of a name would look like text that is left out. */
static AstType *at_one_place(Mac *m, const AstType *type, SrcLoc loc) {
    AstType *t = ds_clone_type(m->c, type);
    const DsVisitor v = { .ctx = &loc, .type = move_type };
    AstDecl *holder = ARENA_ALLOC(m->c->arena, AstDecl);
    *holder = (AstDecl){ .kind = DECL_TYPEALIAS, .loc = loc };
    holder->as.alias_decl.aliased_type = t;
    ds_walk_decl(&v, &holder, NULL);
    return holder->as.alias_decl.aliased_type;
}

/* The name of a resolver comes from how the type is written: `[Int]` and `Array<Int>` are IntArray, `Int?` is
 * IntOptional, `Set<Int>` is IntSet, and `A.B<C, D>` is A_B_C_D. False for types whose name is not an identifier. */
static bool put_resolver_name(Text *t, const AstType *type) {
    if (type->kind == TYPE_ARRAY || type->kind == TYPE_OPTIONAL) {
        if (!put_resolver_name(t, type->as.unary.inner)) return false;
        mac_put(t, type->kind == TYPE_ARRAY ? "Array" : "Optional");
        return true;
    }
    if (type->kind == TYPE_SELF) {
        mac_put(t, "Self");
        return true;
    }
    if (type->kind != TYPE_NAMED || type->as.named.name.backticked) return false;
    static const char *const k_after[] = { "Array", "Optional", "Set" };
    const StrView name = type->as.named.name.name;
    const AstType *base = type->as.named.base;
    if (!base && type->as.named.generic_arg_count == 1 && AMONG(name, k_after)) {
        if (!put_resolver_name(t, type->as.named.generic_args[0])) return false;
        mac_put(t, "%v", name);
        return true;
    }
    if (base) {
        /* It leaves out what comes after generic arguments, so that names of different types would be the same. */
        const bool plain = base->kind == TYPE_SELF || (base->kind == TYPE_NAMED && base->as.named.generic_arg_count == 0);
        if (!plain || !is_after_dot(base, &type->as.named.name) || !put_resolver_name(t, base)) return false;
        mac_put(t, "_");
    }
    mac_put(t, "%v", name);
    for (uint32_t i = 0; i < type->as.named.generic_arg_count; i++) {
        mac_put(t, "_");
        if (!put_resolver_name(t, type->as.named.generic_args[i])) return false;
    }
    return true;
}

static const char *resolver_name(Mac *m, const AstType *type) {
    Text t = { .c = m->c };
    if (!put_resolver_name(&t, type) || (unsigned char)t.ptr[0] >= 0x80) return NULL;
    if (t.ptr[0] >= 'a' && t.ptr[0] <= 'z') t.ptr[0] = (char)(t.ptr[0] - 'a' + 'A');
    mac_put(&t, "Resolver");
    return t.ptr;
}

static bool has_cases(AstDecl *const *list, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!list[i]) continue;
        if (list[i]->kind == DECL_ENUM_CASE) return true;
        if (list[i]->kind != DECL_IF_CONFIG) continue;
        for (uint32_t k = 0; k < list[i]->as.if_config.clause_count; k++) {
            const AstIfConfigClause *c = &list[i]->as.if_config.clauses[k];
            if (has_cases(c->decls, c->decl_count)) return true;
        }
    }
    return false;
}

/* `loc` is where the case is, `at` the place that the expansion gets. */
static bool take_case(Mac *m, const AstEnumCaseElem *e, SrcLoc loc, SrcLoc at, DsVec *cases) {
    if (e->assoc_count != 1) {
        return mac_refuse_name(m, loc, "'@UnionValue' needs exactly one associated value in the case", e->name.name);
    }
    const AstParam *p = &e->assoc_params[0];
    if (p->attrs.count > 0 || p->is_variadic || !p->type) {
        return mac_refuse_name(m, loc, "'@UnionValue' with an unusual associated value in the case", e->name.name);
    }
    UnionCase *k = ARENA_ALLOC(m->c->arena, UnionCase);
    *k = (UnionCase){ .name = &e->name, .label = p->label, .type = p->type, .resolver = resolver_name(m, p->type) };
    if (sv_eq_cstr(k->label, "_")) k->label = sv_empty();
    if (!k->resolver) {
        return mac_refuse_name(m, loc, "the reference compiler's '@UnionValue' makes no valid name from the type of the case",
                               e->name.name);
    }
    k->type = at_one_place(m, k->type, at);
    for (uint32_t i = 0; i < cases->count; i++) {
        if (strcmp(((const UnionCase *)cases->items[i])->resolver, k->resolver) != 0) continue;
        return mac_refuse_name(m, loc, "'@UnionValue' needs a type of its own for the case", e->name.name);
    }
    ds_push(m->c, cases, k);
    return true;
}

static StrView member_name(const AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: return d->as.type_decl.name.name;
        case DECL_TYPEALIAS: return d->as.alias_decl.name.name;
        case DECL_VAR: case DECL_LET: {
            const AstPattern *p = d->as.var_decl.bindings[0].pattern;
            return p && p->kind == PAT_IDENT ? p->as.ident.name : sv_empty();
        }
        default: return sv_empty();
    }
}

/* Members that the expansion has too: the reference compiler rejects these programs. */
static bool check_members(Mac *m, const AstDecl *d, const DsVec *cases, const char *names_type, SrcLoc loc) {
    static const char *const k_added[] = { "allIntentValueTypes", "asIntentValue", "defaultResolverSpecification", "Cases" };
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *x = d->as.type_decl.members[i];
        const StrView name = x ? member_name(x) : sv_empty();
        bool clash = AMONG(name, k_added) || sv_eq_cstr(name, names_type);
        for (uint32_t k = 0; k < cases->count; k++) {
            clash |= sv_eq_cstr(name, ((const UnionCase *)cases->items[k])->resolver);
        }
        if (clash) return mac_refuse_name(m, loc, "'@UnionValue' on an enum with its own member", name);
    }
    return true;
}

static bool is_union_already(Mac *m, const AstDecl *d, const AstType *type);

static const char *access_word(uint64_t mods) {
    return mods & MOD_PUBLIC ? "public " : mods & MOD_PACKAGE ? "package " : mods & MOD_INTERNAL ? "internal " : "";
}

/* The macro repeats the access level of the enum on what it adds. Without one it looks at what is right around the enum,
 * but only for the first extension: *access is that, and *inner is for the second one. */
static bool union_access(Mac *m, const AstDecl *d, const DsScope *scope, SrcLoc loc, const char **access,
                         const char **inner) {
    const uint64_t known = MOD_PUBLIC | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
    if (d->mods & ~known) {
        return mac_refuse(m, loc, "the reference compiler's '@UnionValue' does not work on an enum that is 'package' or "
                                  "has a modifier besides its access level");
    }
    if (is_hidden(d, scope)) return mac_refuse(m, loc, "'@UnionValue' on a private type in a type");
    for (const DsScope *s = scope; s; s = s->parent) {
        const uint64_t outer = s->decl ? s->decl->mods : 0;
        const bool is_extension = s->decl && s->decl->kind == DECL_EXTENSION;
        if (!is_extension && (outer & (MOD_PRIVATE | MOD_FILEPRIVATE)) && !(d->mods & MOD_FILEPRIVATE)) {
            return mac_refuse(m, loc, "the reference compiler's '@UnionValue' does not work in a private type");
        }
        if (!is_extension && (d->mods & MOD_PUBLIC) && !(outer & (MOD_PUBLIC | MOD_OPEN))) {
            return mac_refuse(m, loc, "the reference compiler's '@UnionValue' does not work on a public enum in a type "
                                      "that is not public");
        }
        if (is_extension && !(d->mods & known) && (outer & (MOD_PUBLIC | MOD_PACKAGE))) {
            return mac_refuse(m, loc, "the reference compiler's '@UnionValue' does not work on an enum that gets its access "
                                      "level from an extension");
        }
    }
    *inner = access_word(d->mods);
    *access = !(d->mods & known) && scope && scope->decl ? access_word(scope->decl->mods) : *inner;
    return true;
}

bool mac_expand_union_value(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr) {
    const SrcLoc loc = attr->loc;
    const char *access, *inner;
    DsVec cases = {0};
    if (d->kind != DECL_ENUM) return mac_refuse(m, loc, "'@UnionValue' needs an enum");
    AstCallArg *args;
    uint32_t arg_count;
    if (!ds_parse_attr_args(m->c, attr, &args, &arg_count) || arg_count > 0) {
        return mac_refuse(m, loc, "'@UnionValue' has no arguments");
    }
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *x = d->as.type_decl.members[i];
        if (x && x->kind == DECL_IF_CONFIG && has_cases(&d->as.type_decl.members[i], 1)) {
            return mac_refuse(m, x->loc, "'@UnionValue' on an enum with cases in a '#if'");
        }
        if (!x || x->kind != DECL_ENUM_CASE) continue;
        for (uint32_t k = 0; k < x->as.enum_case.elem_count; k++) {
            if (!take_case(m, &x->as.enum_case.elems[k], x->loc, loc, &cases)) return false;
        }
    }
    if (cases.count == 0) return mac_refuse(m, loc, "'@UnionValue' needs at least one case");
    if (!union_access(m, d, scope, loc, &access, &inner)) return false;
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type) return mac_refuse(m, loc, "'@UnionValue' on a type that an extension cannot name: local, or in a '#if'");
    if (is_union_already(m, d, type)) {
        return mac_refuse(m, loc, "'@UnionValue' on an enum that states one of the conformances itself");
    }
    if (d->as.type_decl.name.backticked) return mac_refuse(m, loc, "'@UnionValue' on a name in backticks");
    const StrView name = d->as.type_decl.name.name;
    if (!check_members(m, d, &cases, mac_format(m, "%.*sCases", (int)name.len, name.ptr), loc)) return false;

    Text t = { .c = m->c };
    put_available(&t, d);
    mac_put(&t, "nonisolated extension %t: _IntentValueRepresentable {\n"
            "%sstatic var allIntentValueTypes: [any _IntentValue.Type] {\n[", type, access);
    for (uint32_t i = 0; i < cases.count; i++) {
        mac_put(&t, "%s%t.self", i ? ", " : "", ((const UnionCase *)cases.items[i])->type);
    }
    mac_put(&t, "]\n}\n%svar asIntentValue: any _IntentValue {\nswitch self {\n", access);
    for (uint32_t i = 0; i < cases.count; i++) {
        const UnionCase *k = (const UnionCase *)cases.items[i];
        mac_put(&t, "case let .%n(%v%s_1):\nreturn _1\n", k->name, k->label, k->label.len ? ": " : "");
    }
    mac_put(&t, "}\n}\n@ResolverSpecificationBuilder<Self> %sstatic var defaultResolverSpecification: "
            "some ResolverSpecification {\n", access);
    for (uint32_t i = 0; i < cases.count; i++) {
        mac_put(&t, "%s()\n", ((const UnionCase *)cases.items[i])->resolver);
    }
    mac_put(&t, "}\n");
    for (uint32_t i = 0; i < cases.count; i++) {
        const UnionCase *k = (const UnionCase *)cases.items[i];
        mac_put(&t, "struct %s: AppIntents.Resolver {\n"
                "func resolve(from input: %t, context: IntentParameterContext<%t>) async throws -> %t? {\n"
                ".%n(%v%sinput)\n}\n}\n", k->resolver, k->type, type, type, k->name, k->label, k->label.len ? ": " : "");
    }
    mac_put(&t, "}\n");
    if (!put_since(m, &t, d)) return false;
    mac_put(&t, "nonisolated extension %t: AppUnionValue {\n%stypealias Cases = %vCases\n"
            "%senum %vCases: String, AppUnionValueCasesProviding {\n%stypealias UnionValue = %t\n",
            type, inner, name, inner, name, d->mods & MOD_PUBLIC ? "public " : "", type);
    for (uint32_t i = 0; i < cases.count; i++) {
        mac_put(&t, "case `%v`\n", ((const UnionCase *)cases.items[i])->name->name);
    }
    mac_put(&t, "}\n}\n");
    if (!add_to_file(m, &t, loc)) return false;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}

/* ---- @AppIntent(.tool), @AppEntity(.generable) ----
 *
 * The trait adds a conformance, unless the type or an extension of it states that conformance already. One that comes
 * with another protocol does not count: the reference compiler adds it then too. */

typedef struct Trait {
    const char *macro, *type, *name, *protocol;
} Trait;
static const Trait k_intent = { "@AppIntent", "AppIntentTraits", "tool", "ToolIntent" };
static const Trait k_entity = { "@AppEntity", "AppEntityTraits", "generable", "GenerableEntity" };

/* Protocols that a type with such a macro has, and that are neither of the two above. */
static const char *const k_other_protocols[] = {
    "AppIntent", "OpenIntent", "DeleteIntent", "SystemIntent", "AudioPlaybackIntent", "AudioStartingIntent",
    "AudioRecordingIntent", "CameraCaptureIntent", "LiveActivityIntent", "LiveActivityStartingIntent",
    "PushToTalkTransmissionIntent", "StartWorkoutIntent", "PauseWorkoutIntent", "ResumeWorkoutIntent", "StartDiveIntent",
    "PlayVideoIntent", "ShowInAppSearchResultsIntent", "SetFocusFilterIntent", "ControlConfigurationIntent",
    "WidgetConfigurationIntent", "URLRepresentableIntent", "PredictableIntent", "UndoableIntent", "SnippetIntent",
    "TargetContentProvidingIntent", "ProgressReportingIntent", "LongRunningIntent", "CancellableIntent",
    "ForegroundContinuableIntent", "CustomIntentMigratedAppIntent", "DeprecatedAppIntent",
    "AppEntity", "TransientAppEntity", "FileEntity", "IndexedEntity", "SyncableEntity", "UniqueAppEntity",
    "OwnershipProvidingEntity", "SnippetRepresentableEntity", "URLRepresentableEntity",
    "Sendable", "Codable", "Encodable", "Decodable", "Hashable", "Equatable", "Comparable", "Identifiable",
    "CustomStringConvertible", "CustomDebugStringConvertible",
};

typedef enum Stated { STATED_NO, STATED_YES, STATED_UNKNOWN } Stated;

static StrView declared_name(const AstDecl *d) {
    if (d->kind == DECL_PROTOCOL) return d->as.type_decl.name.name;
    return member_name(d);
}

/* Is this what an inheritance clause names the protocol of the trait? */
static Stated states(const Mac *m, const AstType *t, const Trait *trait) {
    if (t->kind == TYPE_ATTRIBUTED) return states(m, t->as.attributed.inner, trait);
    if (t->kind == TYPE_SUPPRESSED) return STATED_NO;
    if (t->kind == TYPE_COMPOSITION) {
        Stated all = STATED_NO;
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            const Stated one = states(m, t->as.comp.types[i], trait);
            if (one == STATED_YES || all == STATED_NO) all = one;
            if (all == STATED_YES) return all;
        }
        return all;
    }
    if (t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return STATED_UNKNOWN;
    const AstType *base = t->as.named.base;
    const StrView name = t->as.named.name.name;
    if (base && (base->kind != TYPE_NAMED || base->as.named.base || !sv_eq_cstr(base->as.named.name.name, "AppIntents"))) {
        return STATED_UNKNOWN;
    }
    for (uint32_t i = 0; !base && i < m->sf->decl_count; i++) {
        const AstDecl *d = m->sf->decls[i];
        if (!d || !sv_eq(declared_name(d), name)) continue;
        return d->kind == DECL_PROTOCOL ? STATED_NO : STATED_UNKNOWN; /* a class may have it, an alias may be it */
    }
    if (sv_eq_cstr(name, trait->protocol)) return STATED_YES;
    return AMONG(name, k_other_protocols) ? STATED_NO : STATED_UNKNOWN;
}

static Stated list_states(const Mac *m, const AstDecl *d, const Trait *trait) {
    Stated all = STATED_NO;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const Stated one = states(m, d->as.type_decl.inherits[i], trait);
        if (one == STATED_YES) return one;
        if (one == STATED_UNKNOWN) all = one;
    }
    return all;
}

static bool same_path(const AstType *a, const AstType *b) {
    for (; a && b; a = a->as.named.base, b = b->as.named.base) {
        if (a->kind != TYPE_NAMED || b->kind != TYPE_NAMED || !sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
    }
    return !a && !b;
}

typedef struct ExtSearch {
    Mac *m;
    const Trait *trait;
    const AstType *type;
    bool conditional;       /* in a `#if` */
    Stated found;
} ExtSearch;

static DsWalk search_extension(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    ExtSearch *s = (ExtSearch *)ctx;
    const AstDecl *d = *slot;
    if (d->kind == DECL_IF_CONFIG) return DS_GO;
    if (d->kind != DECL_EXTENSION) return DS_SKIP;
    const AstType *t = d->as.type_decl.ext_type;
    if (!t || t->kind != TYPE_NAMED || !sv_eq(t->as.named.name.name, s->type->as.named.name.name)) return DS_SKIP;
    const bool same = same_path(t, s->type);
    const Stated one = list_states(s->m, d, s->trait);
    if (one == STATED_NO || (one == STATED_UNKNOWN && !same)) return DS_SKIP;
    const bool sure = one == STATED_YES && same && !s->conditional && d->as.type_decl.where_clause.req_count == 0;
    if (!sure) s->found = STATED_UNKNOWN;
    else if (s->found == STATED_NO) s->found = STATED_YES;
    return DS_SKIP;
}

static Stated extension_states(Mac *m, const AstType *type, const Trait *trait) {
    ExtSearch s = { .m = m, .trait = trait, .type = type };
    const DsVisitor v = { .ctx = &s, .decl = search_extension };
    for (uint32_t i = 0; i < m->sf->decl_count; i++) {
        AstDecl *d = m->sf->decls[i];
        if (!d) continue;
        s.conditional = d->kind == DECL_IF_CONFIG;
        if (s.conditional || d->kind == DECL_EXTENSION) ds_walk_decl(&v, &d, NULL);
    }
    return s.found;
}

/* `@UnionValue` adds its conformances in any case, and the reference compiler reports them as redundant then. */
static bool is_union_already(Mac *m, const AstDecl *d, const AstType *type) {
    static const Trait k_added[] = { { NULL, NULL, NULL, "_IntentValueRepresentable" }, { NULL, NULL, NULL, "AppUnionValue" } };
    for (uint32_t i = 0; i < 2; i++) {
        if (list_states(m, d, &k_added[i]) == STATED_YES) return true;
        if (extension_states(m, type, &k_added[i]) == STATED_YES) return true;
    }
    return false;
}

/* `.tool`, `AppIntentTraits.tool` or `AppIntents.AppIntentTraits.tool` */
static bool is_plain(const AstIdent *name, const char *text) { return !name->backticked && sv_eq_cstr(name->name, text); }

static bool is_trait(const AstExpr *e, const Trait *trait) {
    if (e->kind == EXPR_IMPLICIT_MEMBER) return is_plain(&e->as.ident, trait->name);
    if (e->kind != EXPR_MEMBER || !is_plain(&e->as.member.member, trait->name) || !e->as.member.base) return false;
    const AstExpr *type = e->as.member.base;
    if (type->kind == EXPR_IDENT) return is_plain(&type->as.ident, trait->type);
    const AstExpr *module = type->kind == EXPR_MEMBER ? type->as.member.base : NULL;
    if (!module || !is_plain(&type->as.member.member, trait->type) || module->kind != EXPR_IDENT) return false;
    /* `AppIntents::` is the same in the tree, only longer; the macro does not take it */
    return is_plain(&module->as.ident, "AppIntents") &&
           type->as.member.member.loc.offset == module->as.ident.loc.offset + strlen("AppIntents.");
}

bool mac_expand_trait(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr, bool is_entity) {
    const Trait *trait = is_entity ? &k_entity : &k_intent;
    const SrcLoc loc = attr->loc;
    AstCallArg *args;
    uint32_t count;
    if (!ds_parse_attr_args(m->c, attr, &args, &count)) {
        return mac_refuse_name(m, loc, "the arguments cannot be parsed of", attr->name);
    }
    for (uint32_t i = 0; i < count; i++) {
        if (!sv_eq_cstr(args[i].label, "schema")) continue;
        return mac_refuse(m, loc, mac_format(m, "'%s(schema:)' adds what a table in its plug-in says, which is not known here",
                                             trait->macro));
    }
    const AstExpr *e = count == 1 && args[0].label.len == 0 ? args[0].value : NULL;
    if (e && e->kind == EXPR_ARRAY && e->as.array.elem_count == 1) e = e->as.array.elems[0];
    if (!e || !is_trait(e, trait)) {
        return mac_refuse(m, loc, mac_format(m, "'%s' needs its trait written as '.%s' or '[.%s]'", trait->macro,
                                             trait->name, trait->name));
    }
    if (d->kind != DECL_STRUCT && d->kind != DECL_CLASS) {
        return mac_refuse(m, loc, mac_format(m, "'%s' with a trait needs a struct or class", trait->macro));
    }
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type || is_hidden(d, scope)) {
        return mac_refuse(m, loc, mac_format(m, "'%s' on a type that an extension cannot name: local, private in a type, or "
                                                "in a '#if'", trait->macro));
    }
    const Stated own = list_states(m, d, trait);
    const Stated other = own == STATED_YES ? own : extension_states(m, type, trait);
    if (own != STATED_YES && (own == STATED_UNKNOWN || other == STATED_UNKNOWN)) {
        return mac_refuse(m, loc, mac_format(m, "'%s' on a type that may be a '%s' already: not all it inherits is known "
                                                "here", trait->macro, trait->protocol));
    }
    if (other != STATED_YES) {
        Text t = { .c = m->c };
        if (put_available(&t, d) == 0) mac_put(&t, "@available(macOS 27.3, iOS 27.3, visionOS 27.3, *)\n");
        mac_put(&t, "extension %t: AppIntents.%s {\n}\n", type, trait->protocol);
        if (!add_to_file(m, &t, loc)) return false;
    }
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}
