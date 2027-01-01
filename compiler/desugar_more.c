/* Smaller macros of the toolchain and the SDK, one section each. The expansions are those of the reference compiler. */

#include "desugar_macro.h"
#include <string.h>

/* ---- What the sections share ---- */

#define ACCESS (MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE | MOD_PUBLIC | MOD_OPEN)

static AstAttrList available_attrs(Mac *m, AstAttrList list) {
    AstAttrList out = { ARENA_ALLOC_N(m->c->arena, AstAttr, list.count + 1), 0 };
    for (uint32_t i = 0; i < list.count; i++) {
        if (sv_eq_cstr(list.items[i].name, "@available")) out.items[out.count++] = list.items[i];
    }
    return out;
}

/* A plain name, without a qualifier and generic arguments. */
static StrView simple_name(const AstType *t) {
    if (!t || t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count > 0) return sv_empty();
    return t->as.named.name.name;
}

/* ---- @Resolvable ----
 *
 * A distributed actor `$P` next to the protocol `P`, whose remote instances stand for any actor that conforms, and an
 * extension with a body for each requirement. The bodies never run: calls of a remote instance go to the actor system. */

static const char *access_word(uint64_t mods) {
    return mods & MOD_PRIVATE ? "private " : mods & MOD_FILEPRIVATE ? "fileprivate " : mods & MOD_INTERNAL ? "internal "
         : mods & MOD_PACKAGE ? "package " : mods & MOD_PUBLIC ? "public " : "";
}

typedef struct Resolvable {
    Mac *m;
    const AstDecl *proto;
    SrcLoc loc;
    const AstGenericReq *system;    /* the requirement for `ActorSystem`, or NULL */
} Resolvable;

/* The statements that stand for the body of a requirement. */
static bool stub_body(const Resolvable *r, AstStmt ***body, uint32_t *count) {
    Text t = { .c = r->m->c };
    mac_put(&t, "func ds_stub() {\nif #available(macOS 15.0, iOS 18.0, watchOS 11.0, tvOS 18.0, visionOS 2.0, *) {\n"
                "Distributed._distributedStubFatalError()\n} else {\nfatalError()\n}\n}\n");
    AstDecl **decls;
    uint32_t n;
    if (!mac_parse(r->m, &t, r->loc, &decls, &n)) return false;
    *body = decls[0]->as.func_decl.body;
    *count = decls[0]->as.func_decl.body_count;
    return true;
}

static bool push_stub(const Resolvable *r, const AstDecl *member, DsVec *out) {
    Mac *m = r->m;
    const bool is_func = member->kind == DECL_FUNC;
    if (member->kind == DECL_IF_CONFIG) return mac_refuse(m, member->loc, "'#if' in a protocol with '@Resolvable'");
    if (!is_func && member->kind != DECL_VAR) return true; /* the reference compiler leaves these out as well */
    if (member->mods & ACCESS) return mac_refuse(m, member->loc, "a requirement with an access level");
    AstDecl *d = ds_clone_decl(m->c, member);
    d->mods |= r->proto->mods & ACCESS;
    ds_push(m->c, out, d);
    if (is_func) {
        d->as.func_decl.has_body = true;
        return stub_body(r, &d->as.func_decl.body, &d->as.func_decl.body_count);
    }
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    const bool plain = d->as.var_decl.binding_count == 1 && b->pattern && b->pattern->kind == PAT_IDENT && b->type;
    if (!plain || b->accessor_count == 0) {
        return mac_refuse(m, member->loc, "a requirement that is not 'var name: Type { get }'");
    }
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        AstAccessor *a = &b->accessors[i];
        a->has_body = true;
        if (!stub_body(r, &a->body, &a->body_count)) return false;
    }
    return true;
}

/* What a primary associated type must conform to, or NULL. */
static bool associated_bound(const Resolvable *r, StrView name, AstType **bound) {
    *bound = NULL;
    for (uint32_t i = 0; i < r->proto->as.type_decl.member_count; i++) {
        const AstDecl *d = r->proto->as.type_decl.members[i];
        if (d->kind != DECL_ASSOCIATEDTYPE || !sv_eq(d->as.alias_decl.name.name, name)) continue;
        if (d->as.alias_decl.inherit_count > 1) {
            return mac_refuse(r->m, d->loc, "'@Resolvable' with an associated type that has a list of protocols");
        }
        if (d->as.alias_decl.inherit_count == 1) *bound = d->as.alias_decl.inherits[0];
    }
    return true;
}

/* `<ActorSystem, T>` and `where ActorSystem: S, T: P`. */
static bool put_stub_generics(const Resolvable *r, Text *names, Text *bounds) {
    static const char k_system[] = "ActorSystem";
    const AstGenericClause *g = &r->proto->as.type_decl.generics;
    const bool generic = r->system && r->system->kind == REQ_CONFORM;
    bool named = false;
    uint32_t bound_count = 0;
    for (uint32_t i = 0; i < g->param_count; i++) named |= sv_eq_cstr(g->params[i].name.name, k_system);
    if (generic) {
        mac_put(bounds, " where ActorSystem: %t", r->system->rhs);
        bound_count++;
    }
    if (generic && !named) mac_put(names, "<ActorSystem");
    for (uint32_t i = 0; i < g->param_count; i++) {
        const AstIdent *name = &g->params[i].name;
        AstType *bound;
        if (!associated_bound(r, name->name, &bound)) return false;
        mac_put(names, names->len ? ", %n" : "<%n", name);
        if (bound) mac_put(bounds, bound_count++ ? ", %n: %t" : " where %n: %t", name, bound);
    }
    if (names->len) mac_put(names, ">");
    return true;
}

/* Only `ActorSystem` itself counts: for `Self.ActorSystem` or the other way round, `S == ActorSystem`, the reference
 * compiler's actor has no actor system of its own. */
static bool find_actor_system(Resolvable *r) {
    const AstWhereClause *w = &r->proto->as.type_decl.where_clause;
    for (uint32_t i = 0; i < w->req_count; i++) {
        if (!sv_eq_cstr(simple_name(w->reqs[i].lhs), "ActorSystem")) continue;
        if (r->system) return mac_refuse(r->m, r->loc, "'@Resolvable' with two requirements for 'ActorSystem'");
        r->system = &w->reqs[i];
    }
    return true;
}

bool mac_expand_resolvable(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Resolvable r = { .m = m, .proto = d, .loc = attr->loc };
    if (d->kind != DECL_PROTOCOL) return mac_refuse(m, r.loc, "'@Resolvable' needs a protocol");
    const AstIdent *name = &d->as.type_decl.name;
    if (owner) return mac_refuse(m, r.loc, "'@Resolvable' on a protocol in another type");
    if (name->backticked) return mac_refuse(m, r.loc, "'@Resolvable' on a protocol with a name in backticks");
    if (d->mods & ~ACCESS) return mac_refuse(m, r.loc, "'@Resolvable' on a protocol with a modifier");
    Text names = { .c = m->c }, bounds = { .c = m->c }, t = { .c = m->c };
    if (!find_actor_system(&r) || !put_stub_generics(&r, &names, &bounds)) return false;
    const char *access = access_word(d->mods);
    mac_put(&t, "%sdistributed actor " DOLLAR "%n", access, name);
    mac_append(&t, &names);
    mac_put(&t, ": %n, Distributed._DistributedActorStub", name);
    mac_append(&t, &bounds);
    mac_put(&t, " {\n");
    if (r.system && r.system->kind == REQ_SAME_TYPE) mac_put(&t, "%stypealias ActorSystem = %t\n", access, r.system->rhs);
    mac_put(&t, "}\nextension %n where Self: Distributed._DistributedActorStub {\n}\n", name);
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, &t, r.loc, &decls, &count)) return false;
    if (count != 2) return mac_refuse(m, r.loc, "the expansion is not an actor and an extension");
    DsVec stubs = {0};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        if (!push_stub(&r, d->as.type_decl.members[i], &stubs)) return false;
    }
    decls[0]->attrs = available_attrs(m, d->attrs);
    decls[1]->attrs = available_attrs(m, d->attrs);
    decls[1]->as.type_decl.members = (AstDecl **)stubs.items;
    decls[1]->as.type_decl.member_count = stubs.count;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    ds_push(m->c, out, d);
    ds_push(m->c, out, decls[0]);
    if (d->as.type_decl.member_count > 0) ds_push(m->c, &m->added, decls[1]);
    return true;
}

/* ---- @SessionPropertyEntry ----
 *
 * The property becomes computed, and a key type next to it has the initial value. */

/* The type of the key's value and the value itself: `nil` if the property is optional and has none. */
static bool entry_default(Mac *m, const AstPatternBinding *b, SrcLoc loc, AstType **type, AstExpr **value) {
    AstType *written = b->type;
    const bool optional = written && (written->kind == TYPE_OPTIONAL || written->kind == TYPE_IUO);
    if (written && written->kind == TYPE_IUO) {
        written = ds_unary_type(m->c, TYPE_OPTIONAL, written->as.unary.inner, written->loc);
    }
    if (!b->init && !optional) return mac_refuse(m, loc, "'@SessionPropertyEntry' on a property without a value");
    *type = mac_property_type(m, written, b->init, loc);
    *value = b->init ? b->init : ds_nil(m->c, loc);
    return *type != NULL;
}

/* `extension SessionPropertyValues`: there only the reference compiler accepts the macro. */
static bool extends_session_values(const AstDecl *owner) {
    if (!owner || owner->kind != DECL_EXTENSION) return false;
    const AstType *t = owner->as.type_decl.ext_type;
    if (!t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return false;
    if (t->as.named.base && !sv_eq_cstr(simple_name(t->as.named.base), "FoundationModels")) return false;
    return sv_eq_cstr(t->as.named.name.name, "SessionPropertyValues");
}

bool mac_expand_session_entry(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    static const uint64_t k_allowed = ACCESS | MOD_FINAL | MOD_NONISOLATED | MOD_PRIVATE_SET | MOD_FILEPRIV_SET |
                                      MOD_INTERNAL_SET | MOD_PACKAGE_SET | MOD_PUBLIC_SET;
    const SrcLoc loc = attr->loc;
    if (!extends_session_values(owner) || mac_declares_type(m, "SessionPropertyValues")) {
        return mac_refuse(m, loc, "'@SessionPropertyEntry' outside of an extension of 'SessionPropertyValues'");
    }
    if (d->kind != DECL_VAR) return mac_refuse(m, loc, "'@SessionPropertyEntry' needs a 'var'");
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    if (d->as.var_decl.binding_count != 1 || !b->pattern || b->pattern->kind != PAT_IDENT ||
        b->pattern->as.ident.backticked) {
        return mac_refuse(m, loc, "'@SessionPropertyEntry' needs a single name without backticks");
    }
    if (b->has_accessor_block || b->accessor_count > 0) {
        return mac_refuse(m, loc, "'@SessionPropertyEntry' on a property with accessors or observers");
    }
    if (d->mods & ~k_allowed) return mac_refuse(m, loc, "'@SessionPropertyEntry' with a modifier that is not known here");
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        const bool kept = sv_eq_cstr(a->name, "@available") || sv_eq_cstr(a->name, "@MainActor") ||
                          sv_eq_cstr(a->name, "@preconcurrency");
        if (a != attr && !kept) return mac_refuse_name(m, a->loc, "'@SessionPropertyEntry' together with", a->name);
    }
    AstType *type;
    AstExpr *value;
    if (!entry_default(m, b, loc, &type, &value)) return false;
    const StrView name = b->pattern->as.ident.name;
    Text key = { .c = m->c }, a = { .c = m->c };
    mac_begin_members(&key, owner->kind);
    mac_put(&key, "private struct __Key_%v: FoundationModels.SessionPropertyKey {\nstatic var defaultValue: %t {\n"
                  "get { %e }\n}\n}", name, type, value);
    DsVec keys = {0};
    if (!mac_end_members(m, &key, loc, &keys)) return false;
    ((AstDecl *)keys.items[0])->attrs = available_attrs(m, d->attrs);
    AstDecl *copy = ARENA_ALLOC(m->c->arena, AstDecl);
    AstPatternBinding *binding = ARENA_ALLOC(m->c->arena, AstPatternBinding);
    *copy = *d;
    *binding = *b;
    copy->attrs = mac_without_attr(m, d->attrs, attr);
    copy->as.var_decl.bindings = binding;
    if (!binding->type) binding->type = ds_clone_type(m->c, type);
    binding->init = NULL;
    mac_put(&a, "get { self[__Key_%v.self] }\nset { self[__Key_%v.self] = newValue }\n"
                "_modify { yield &self[__Key_%v.self] }", name, name, name);
    if (!mac_set_accessors(m, binding, &a, loc)) return false;
    ds_push(m->c, out, copy);
    ds_push(m->c, out, keys.items[0]);
    return true;
}

/* ---- @ReportableMetadata ----
 *
 * A dictionary of the properties. The reference compiler's macro sees only what is written: it takes the first name of
 * each declaration, if its annotation is one of these names, computed properties included, and leaves out all others. */

static bool is_reportable_type(const AstType *t) {
    static const char *const k_types[] = {
        "Int", "Int8", "Int16", "Int32", "Int64", "UInt", "UInt8", "UInt16", "UInt32", "UInt64", "Float", "Double",
        "CGFloat", "Bool", "String", "Date", NULL,
    };
    const StrView name = simple_name(t);
    for (const char *const *k = k_types; name.len > 0 && *k; k++) {
        if (sv_eq_cstr(name, *k)) return true;
    }
    return false;
}

/* `(Int)` is not one of the names, but the tree is that of `Int`. */
static bool is_in_parens(const Mac *m, const AstType *t) {
    const char *from = m->c->source.ptr, *end = from + m->c->source.len;
    const char *before = from + t->as.named.name.loc.offset, *after = before + t->as.named.name.name.len;
    while (before > from && strchr(" \t\r\n`", before[-1])) before--;
    while (after < end && strchr(" \t\r\n`", *after)) after++;
    return (before > from && before[-1] == '(') || (after < end && *after == ')');
}

/* Is there a `#if` between the braces of the type? Its members are left out of the dictionary, but an earlier stage has
 * already put those of the branch that is taken in its place. */
static bool has_conditional_members(const Mac *m, const AstDecl *d) {
    const StrView source = m->c->source;
    Lexer lex;
    lexer_init(&lex, source.ptr + d->loc.offset, (uint32_t)source.len - d->loc.offset);
    uint32_t depth = 0;
    for (Token t = lexer_next(&lex); t.kind != TOK_EOF; t = lexer_next(&lex)) {
        if (t.kind == TOK_LBRACE) depth++;
        if (t.kind == TOK_HASH_IF && depth == 1) return true;
        if (t.kind == TOK_RBRACE && --depth == 0) return false;
    }
    return true;
}

/* The key in `@ReportableMetadataKey("key")` as it is between the quotes; without a plain literal it is the name. */
static bool reportable_key(Mac *m, const AstAttr *attr, StrView *key) {
    AstCallArg *args;
    uint32_t count;
    if (!ds_parse_attr_args(m->c, attr, &args, &count) || count != 1) {
        return mac_refuse(m, attr->loc, "'@ReportableMetadataKey' needs one argument");
    }
    const AstExpr *e = args[0].value;
    const StrView text = e->as.lit;
    const bool quoted = e->kind == EXPR_STRING && text.len >= 2 && text.ptr[0] == '"' && text.ptr[text.len - 1] == '"';
    if (!quoted || sv_starts_with_cstr(text, "\"\"\"")) {
        return mac_refuse(m, attr->loc, "'@ReportableMetadataKey' with something else than a literal in one line");
    }
    *key = sv_make(text.ptr + 1, text.len - 2);
    return true;
}

/* Is it `@Name` or `@Module::Name`? `@Module.Name` is another kind of node to the macro, which passes it over (measured). */
static bool is_mark(const AstAttr *a, const char *name) {
    StrView s = a->name;
    for (uint32_t i = 0; i + 1 < s.len; i++) {
        if (s.ptr[i] != ':' || s.ptr[i + 1] != ':') continue;
        s = sv_make(s.ptr + i + 2, s.len - i - 2);
        return sv_eq_cstr(s, name);
    }
    return s.len > 1 && s.ptr[0] == '@' && sv_eq_cstr(sv_make(s.ptr + 1, s.len - 1), name);
}

/* Adds one line of the dictionary, or nothing. */
static bool put_reportable(Mac *m, Text *t, AstDecl *d, uint32_t *entries) {
    const AstAttr *marks[2] = { NULL, NULL };    /* the key, and that it is ignored */
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        const bool is_key = is_mark(a, "ReportableMetadataKey");
        if (!is_key && !is_mark(a, "ReportableMetadataIgnored")) continue;
        if (marks[!is_key]) return mac_refuse_name(m, a->loc, "twice on one property:", a->name);
        marks[!is_key] = a;
    }
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[0];
        const bool named = b->pattern && b->pattern->kind == PAT_IDENT;
        const bool reported = !marks[1] && named && is_reportable_type(b->type) && !is_in_parens(m, b->type);
        if (reported && (d->mods & (MOD_STATIC | MOD_CLASS))) {
            return mac_refuse(m, d->loc, "'@ReportableMetadata' on a type with a static property that it would report");
        }
        if (reported) {
            const AstIdent *name = &b->pattern->as.ident;
            mac_put(t, (*entries)++ ? ",\n" : "[\n");
            StrView key;
            if (marks[0] && !reportable_key(m, marks[0], &key)) return false;
            if (marks[0]) mac_put(t, "\"%v\": ReportableMetadataValue(%n)", key, name);
            else mac_put(t, "\"%n\": ReportableMetadataValue(%n)", name, name);
        }
    }
    for (int i = 0; i < 2; i++) {
        const AstAttr *a = marks[i];
        /* the list is a new one after the first mark is gone */
        for (uint32_t j = 0; a && j < d->attrs.count; j++) {
            if (d->attrs.items[j].loc.offset != a->loc.offset) continue;
            d->attrs = mac_without_attr(m, d->attrs, &d->attrs.items[j]);
            break;
        }
    }
    return true;
}

static const char *own_metadata(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *t = d->as.type_decl.inherits[i];
        if (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "ReportableMetadata")) {
            return "'@ReportableMetadata' on a type that says it conforms already";
        }
    }
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *x = d->as.type_decl.members[i];
        for (uint32_t j = 0; (x->kind == DECL_VAR || x->kind == DECL_LET) && j < x->as.var_decl.binding_count; j++) {
            const AstPattern *p = x->as.var_decl.bindings[j].pattern;
            if (p && p->kind == PAT_IDENT && sv_eq_cstr(p->as.ident.name, "metadataDictionary")) {
                return "'@ReportableMetadata' on a type with its own 'metadataDictionary'";
            }
        }
    }
    return NULL;
}

bool mac_expand_reportable(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr) {
    const SrcLoc loc = attr->loc;
    if (d->kind != DECL_STRUCT && d->kind != DECL_CLASS) {
        return mac_refuse(m, loc, "'@ReportableMetadata' needs a struct or class");
    }
    const char *own = own_metadata(d);
    if (own) return mac_refuse(m, loc, own);
    if (m->c->source.len == 0) {
        return mac_refuse(m, loc, "'@ReportableMetadata' needs the source text, which was not passed on");
    }
    if (has_conditional_members(m, d)) return mac_refuse(m, loc, "'#if' in a type with '@ReportableMetadata'");
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type) return mac_refuse(m, loc, "'@ReportableMetadata' on a local type or in an extension with conditions");
    Text t = { .c = m->c }, ext = { .c = m->c };
    uint32_t entries = 0;
    mac_begin_members(&t, d->kind);
    mac_put(&t, "public var metadataDictionary: [String: ReportableMetadataValue] {\nreturn ");
    DsVec members = {0};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        AstDecl *copy = ARENA_ALLOC(m->c->arena, AstDecl);
        *copy = *d->as.type_decl.members[i];
        if (!put_reportable(m, &t, copy, &entries)) return false;
        ds_push(m->c, &members, copy);
    }
    mac_put(&t, entries ? "\n]\n}" : "[:]\n}");
    mac_put(&ext, "extension %t: StateReporting.ReportableMetadata {\n}\n", type);
    AstDecl **decls;
    uint32_t count;
    if (!mac_end_members(m, &t, loc, &members) || !mac_parse(m, &ext, loc, &decls, &count)) return false;
    ds_push(m->c, &m->added, decls[0]);
    d->as.type_decl.members = (AstDecl **)members.items;
    d->as.type_decl.member_count = members.count;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}
