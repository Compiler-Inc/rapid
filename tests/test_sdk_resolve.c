/* test_sdk_resolve: names, extended types, conformances and default implementations.
 * usage: test_sdk_resolve                 small inputs written here
 *        test_sdk_resolve --text <dir>    every *.swiftinterface of a directory, Swift only
 *        test_sdk_resolve --work <dir> <out> [<interfaces>]    the extracted data, compared with the
 *                                         stock compiler; built with -DSDK_RESOLVE_WORK and the loaders
 *        test_sdk_resolve --known <dir> <out> <list>    as --work; fails if a difference is not in the list
 *        test_sdk_resolve --wrong <dir> <out>    the same with some names changed: they must be found
 */
#include "../sdk/sdk_build.h"
#include "../compiler/parser.h"

#include <dirent.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#ifdef SDK_RESOLVE_WORK
#include "sdk_resolve_check.h"
#endif

static int g_pass, g_fail;

static void check(bool ok, const char *what) {
    if (ok) { g_pass++; return; }
    g_fail++;
    printf("FAIL %s\n", what);
}

/* ---- A loader for source text ---- */

static const char *cstr(SdkBuild *b, StrView s) { return arena_copy_sv(&b->arena, s).ptr; }

static const char *full_name(SdkBuild *b, const char *base, const AstParam *p, uint32_t n) {
    size_t len = strlen(base) + 3;
    for (uint32_t i = 0; i < n; i++) len += p[i].label.len + p[i].name.name.len + 2;
    char *s = arena_alloc(&b->arena, len, 1), *o = s + snprintf(s, len, "%s(", base);
    for (uint32_t i = 0; i < n; i++) {
        StrView l = p[i].label.len ? p[i].label : p[i].name.name;
        o += snprintf(o, len - (size_t)(o - s), "%.*s:", (int)l.len, l.ptr);
    }
    strcpy(o, ")");
    return s;
}

static bool is_unavailable(const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        StrView a = d->attrs.items[i].raw_args;
        if (!sv_eq_cstr(d->attrs.items[i].name, "@available")) continue;
        while (a.len && (*a.ptr == '(' || *a.ptr == ' ')) { a.ptr++; a.len--; }
        if (sv_starts_with_cstr(a, "*, unavailable") || sv_starts_with_cstr(a, "iOS, unavailable")) return true;
    }
    return false;
}

static SdkDeclId add(SdkBuild *b, SdkModuleId m, SdkDeclId parent, AstDecl *d, uint32_t element, const char *name) {
    SdkDeclId id = sdk_build_add_decl(b);
    SdkBuildDecl *o = &b->decls[id];
    o->ast = d;
    o->element = element;
    o->kind = d->kind;
    o->name = o->full_name = name;
    o->module = m;
    o->parent = parent;
    o->mods = d->mods;
    if (d->mods & (MOD_STATIC | MOD_CLASS)) o->flags |= SDK_DECL_STATIC;
    if (is_unavailable(d)) o->flags |= SDK_DECL_UNAVAILABLE;
    if (parent) sdk_build_add_member(b, parent, id);
    else sdk_build_push(&b->modules[m].decls, &b->modules[m].decl_count, &b->modules[m].decl_cap, id);
    return id;
}

static void load_decl(SdkBuild *b, SdkModuleId m, SdkDeclId parent, AstDecl *d);

static void load_config(SdkBuild *b, SdkModuleId m, SdkDeclId parent, AstDecl *d) {
    const AstExpr *c = d->as.if_config.clauses[0].condition;
    bool embedded = c && c->kind == EXPR_IDENT && sv_eq_cstr(c->as.ident.name, "$Embedded");
    uint32_t pick = embedded ? 1 : 0;
    if (pick >= d->as.if_config.clause_count) return;
    for (uint32_t i = 0; i < d->as.if_config.clauses[pick].decl_count; i++)
        load_decl(b, m, parent, d->as.if_config.clauses[pick].decls[i]);
}

static void load_func(SdkBuild *b, SdkModuleId m, SdkDeclId parent, AstDecl *d) {
    const char *base = d->kind == DECL_INIT ? "init" : d->kind == DECL_DEINIT ? "deinit"
                     : d->kind == DECL_SUBSCRIPT ? "subscript" : cstr(b, d->as.func_decl.name.name);
    const char *full = full_name(b, base, d->as.func_decl.params, d->as.func_decl.param_count);
    SdkDeclId id = add(b, m, parent, d, 0, base);
    b->decls[id].full_name = full;
}

static void load_decl(SdkBuild *b, SdkModuleId m, SdkDeclId parent, AstDecl *d) {
    switch (d->kind) {
        case DECL_IMPORT: case DECL_ERROR: case DECL_POUND_EXPR: case DECL_STMT: return;
        case DECL_IF_CONFIG: load_config(b, m, parent, d); return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION: {
            SdkDeclId id = add(b, m, parent, d, 0, d->kind == DECL_EXTENSION ? "" : cstr(b, d->as.type_decl.name.name));
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) load_decl(b, m, id, d->as.type_decl.members[i]);
            return;
        }
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++)
                add(b, m, parent, d, i, cstr(b, d->as.enum_case.elems[i].name.name));
            return;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPattern *p = d->as.var_decl.bindings[i].pattern;
                add(b, m, parent, d, i, p && p->kind == PAT_IDENT ? cstr(b, p->as.ident.name) : "_");
            }
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: load_func(b, m, parent, d); return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: add(b, m, parent, d, 0, cstr(b, d->as.alias_decl.name.name)); return;
        default: add(b, m, parent, d, 0, cstr(b, d->as.macro_decl.name.name)); return;
    }
}

/* What the stock tools would give: `Pair<A, B> where A: Hashable, B == Int`, and an extension of it. */
static AstType *named(SdkBuild *b, AstType *base, const char *name) {
    AstType *t = ARENA_ALLOC(&b->arena, AstType);
    t->kind = TYPE_NAMED;
    t->as.named.base = base;
    t->as.named.name.name = sv_from_cstr(name);
    return t;
}

static void give_generics(SdkBuild *b) {
    for (uint32_t i = 1; i < b->decl_count; i++) {
        if (strcmp(b->decls[i].name, "Pair") || b->decls[i].kind != DECL_STRUCT) continue;
        SdkBuildGenerics *g = ARENA_ALLOC(&b->arena, SdkBuildGenerics);
        g->params = ARENA_ALLOC_N(&b->arena, SdkGenericParam, 2);
        g->params[0].name = "A";
        g->params[1].name = "B";
        g->params[1].index = 1;
        g->param_count = 2;
        g->requirements = ARENA_ALLOC_N(&b->arena, SdkRequirement, 3);
        g->requirement_count = 3;
        g->requirements[0] = (SdkRequirement){ SDK_REQ_CONFORMS, named(b, NULL, "A"), named(b, named(b, NULL, "Swift"), "Hashable"), 0, NULL };
        g->requirements[1] = (SdkRequirement){ SDK_REQ_SAME_TYPE, named(b, NULL, "B"), named(b, named(b, NULL, "Swift"), "Int"), 0, NULL };
        g->requirements[2] = (SdkRequirement){ SDK_REQ_NOT_COPYABLE, named(b, NULL, "B"), NULL, 0, NULL };
        b->decls[i].generics = g;
    }
}

static bool load_text(SdkBuild *b, const char *module, StrView text) {
    SdkModuleId m = sdk_build_find_module(b, sv_from_cstr(module));
    b->modules[m].text = text;
    ParseResult res;
    SourceFile *f = parse_source_file(&b->arena, text.ptr, text.len, &res);
    if (!res.ok)
        printf("%s: line %u: %s\n", module, res.first_error.loc.line, res.first_error.msg);
    for (uint32_t i = 0; f && i < f->decl_count; i++) load_decl(b, m, SDK_NONE, f->decls[i]);
    return res.ok;
}

/* ---- Questions ---- */

static SdkDeclId find(const SdkBuild *b, SdkDeclId nominal, const char *module, const char *name) {
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->nominal != nominal || strcmp(d->full_name, name)) continue;
        if (module && strcmp(b->modules[d->module].info.name, module)) continue;
        return i;
    }
    printf("no %s.%s\n", module ? module : "", name);
    return SDK_NONE;
}

static const SdkConformance *conformance(const SdkBuild *b, SdkDeclId n, SdkDeclId p) {
    const SdkConformance *found = NULL;
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        if (b->conformances[i].nominal != n || b->conformances[i].protocol != p) continue;
        if (found) check(false, "a conformance is there once");
        found = &b->conformances[i];
    }
    return found;
}

static const AstType *var_type(const SdkBuild *b, SdkDeclId id) {
    return id ? b->decls[id].ast->as.var_decl.bindings[b->decls[id].element].type : NULL;
}

static const AstType *alias_type(const SdkBuild *b, SdkDeclId id) {
    return id ? b->decls[id].ast->as.alias_decl.aliased_type : NULL;
}

/* ---- Small inputs ---- */

#define HEADER "// swift-interface-format-version: 1.0\n"      /* the parser looks for it */

static const char SWIFT_TEXT[] = HEADER
    "@_marker public protocol Copyable {\n}\n@_marker public protocol Escapable {\n}\n"
    "@_marker public protocol BitwiseCopyable : ~Escapable {\n}\n"
    "@_marker public protocol SendableMetatype : ~Copyable, ~Escapable {\n}\n"
    "@_marker public protocol Sendable : Swift::SendableMetatype {\n}\n"
    "public protocol Equatable : ~Copyable {\n  static func == (lhs: Self, rhs: Self) -> Swift::Bool\n}\n"
    "public protocol Hashable : Swift::Equatable {\n  func hash(into: inout Swift::Int)\n  var hashValue: Swift::Int { get }\n}\n"
    "extension Swift::Hashable {\n  public var hashValue: Swift::Int { get }\n}\n"
    "public protocol RawRepresentable {\n  associatedtype RawValue\n  var rawValue: Self.RawValue { get }\n}\n"
    "public protocol Encodable {\n  func encode(_ x: Swift::Int)\n  func encode(_ x: Swift::Bool)\n}\n"
    "extension Swift::Encodable {\n  public func encode(_ x: Swift::Bool)\n}\n"
    "public protocol Decodable {\n}\npublic typealias Codable = Swift::Decodable & Swift::Encodable\n"
    "@frozen public struct Int : Swift::Hashable {\n}\n@frozen public struct Bool {\n}\n"
    "@frozen public struct Array<Element> {\n  public typealias Element = Element\n  public typealias Index = Swift::Int\n}\n"
    "@frozen public struct Dictionary<Key, Value> where Key : Swift::Hashable {\n}\n"
    "@frozen public enum Optional<Wrapped> : ~Swift::Copyable where Wrapped : ~Swift::Copyable {\n  case none\n  case some(Wrapped)\n}\n"
    "extension Swift::Optional : Swift::Copyable where Wrapped : Swift::Copyable {\n}\n"
    "extension Swift::Optional : Swift::Equatable where Wrapped : Swift::Equatable {\n}\n"
    "public typealias AnyObject = Builtin::AnyObject\n"
    "public protocol Sequence<Element> {\n  associatedtype Element\n  associatedtype Iterator\n  func next() -> Self.Element?\n}\n"
    "extension Swift::Sequence {\n  public func first() -> Element?\n  public typealias Pair = (Element, Element)\n}\n";

static const char CORE_TEXT[] = HEADER
    "import Swift\n"
    "@_originallyDefinedIn(module: \"Kit\", iOS 18.0)\npublic protocol Shape : Swift::Sendable {\n  associatedtype Body : Core::Shape\n  var body: Self.Body { get }\n}\n"
    "@_originallyDefinedIn(module: \"Old\", iOS 18.0)\npublic struct Moved {\n}\n"
    "public struct Core {\n  public struct Inner {\n  }\n}\n"
    "public class Base {\n  public struct Token : Swift::Hashable {\n  }\n}\n"
    "public struct Data {\n}\n";

static const char KIT_TEXT[] = HEADER
    "// a comment\nimport Swift\n@_exported public import Core\n"
    "public struct Outer<T> {\n  public struct Mid {\n    public var t: T\n  }\n}\n"
    "extension Kit::Outer.Kit::Mid {\n  public enum Leaf {\n    case a, b\n  }\n}\n"
    "extension Kit::Outer.Kit::Mid.Kit::Leaf : Swift::Hashable {\n  public var me: Kit::Outer<Swift::Int>.Kit::Mid.Kit::Leaf { get }\n}\n"
    "public typealias Short = Kit::Outer<Swift::Int>\n"
    "extension Kit::Short {\n  public var viaAlias: Self.Mid { get }\n}\n"
    "public class Derived : Core::Base, Swift::Codable {\n  public var token: Token { get }\n  @inlinable public func f() {\n    let x: Token? = nil\n    struct Local {}\n    let y = x as? Local\n    _ = [Data]()\n  }\n}\n"
    "public struct Data {\n}\n"
    "public struct User {\n  public var ours: Data\n  public var theirs: Core::Data\n  public var moved: Old::Moved\n  public var through: Kit::Shape.Type\n  public var inner: Core.Core.Inner\n  public var index: [Swift::Int].Index\n  public func opaque() -> @_opaqueReturnTypeOf(\"$s\", 0) __\n  public var bad: Kit::Missing\n}\n"
    "public struct Bag<E> : Swift::Sequence {\n  public typealias Element = E\n  public typealias Iterator = E\n  public func next() -> E?\n  public var one: Element\n}\n"
    "public func use<S>(_ s: S, _ e: S.Element) -> S.Iterator where S : Swift::Sequence, S.Element == Swift::Int\n"
    "public enum Mode : Swift::Int {\n  case on\n  case off\n}\n"
    "public enum Loaded {\n  case value(Swift::Int)\n  case nothing\n}\n"
    "public struct Unique : ~Swift::Copyable {\n}\n"
    "public struct Closed {\n}\n@available(*, unavailable)\nextension Kit::Closed : @unchecked Swift::Sendable {\n}\n"
    "public protocol Square : Core::Shape {\n}\n"
    "public struct Tile<Content> {\n}\nextension Kit::Tile : Core::Shape where Content : Core::Shape {\n}\nextension Kit::Tile : Kit::Square where Content : Kit::Square {\n}\n"
    "@resultBuilder public struct Maker {\n}\npublic typealias Maybe = Swift::Optional<Swift::Int>\n"
    "@resultBuilder public struct fold {\n}\n"
    "public func collect(@fold _ values: () -> Swift::Int)\n"
    "public protocol Folded {\n@fold func value() -> Swift::Int\n}\n"
    "@resultBuilder public struct discardableResult {\n}\n"
    "@discardableResult public func ordinary() -> Swift::Int\n"
    "public func all(_ a: inout Swift::Int, x: Kit::Maybe? = nil, done: @escaping (Swift::Int, Swift::Int) -> (), more: any Core::Shape, @Kit::Maker tail: () -> Swift::Int)\n"
    "@propertyWrapper public struct Box<V> {\n  public init?(_ v: V, kind: Any.Type)\n  public subscript(i: Swift::Int) -> V { get }\n  @Kit::Box public var wrapped: V\n}\n"
    "public struct Pair<A, B> where A : Swift::Hashable, B == Swift::Int {\n  public var inside: A\n}\nextension Kit::Pair {\n  public var outside: A { get }\n}\n"
    "public struct Holder<T> where T : ~Swift::Copyable {\n}\nextension Kit::Holder : Swift::Equatable {\n}\nextension Kit::Holder : Swift::Decodable where T : ~Swift::Copyable {\n}\n";

static const char CONCURRENCY_TEXT[] = HEADER "public struct Task {\n}\n";

/* Two header modules: names without a module, by C name, and with the module that only declares them forward. */
static const char HEAD_TEXT[] = HEADER "open class Renamed {\n  public struct Key {\n  }\n}\npublic struct plain_t {\n}\n";
static const char USER_TEXT[] = HEADER
    "public struct Uses {\n  public var bare: plain_t\n  public var forward: Other.OldName\n  public var task: Swift.Task\n"
    "  public var none: nowhere_t\n  public var stock: __C.OldName.Key\n}\n";

static void load_headers(SdkBuild *b) {
    static const char *const names[] = { "Head", "Other" };
    const char *const texts[] = { HEAD_TEXT, USER_TEXT };
    for (int i = 0; i < 2; i++) {
        SdkModuleId m = sdk_build_add_module(b, names[i]);
        uint32_t from = b->decl_count;
        check(load_text(b, names[i], sv_from_cstr(texts[i])), "the text of a header module parses");
        b->modules[m].clang_text = b->modules[m].text;
        b->modules[m].text = sv_empty();
        b->modules[m].info.flags |= SDK_MOD_CLANG;
        for (uint32_t d = from; d < b->decl_count; d++) {
            b->decls[d].from_clang_text = true;
            SdkForeign *f = ARENA_ALLOC(&b->arena, SdkForeign);
            f->c_name = strcmp(b->decls[d].name, "Renamed") ? b->decls[d].name : "OldName";
            if (b->decls[d].kind == DECL_STRUCT || b->decls[d].kind == DECL_CLASS) b->decls[d].foreign = f;
        }
    }
}

static void build_small(SdkBuild *b, FILE *report) {
    sdk_build_init(b, "", "arm64-apple-ios27.3-simulator", report);
    static const char *const names[] = { "Swift", "Core", "Kit" };
    for (int i = 0; i < 3; i++) sdk_build_add_module(b, names[i]);
    SdkModuleId old = sdk_build_add_module(b, "Old");
    b->modules[old].info.name = b->modules[old].info.abi_name = "Old";
    check(load_text(b, "Swift", sv_from_cstr(SWIFT_TEXT)), "the text of Swift parses");
    check(load_text(b, "Core", sv_from_cstr(CORE_TEXT)), "the text of Core parses");
    check(load_text(b, "Kit", sv_from_cstr(KIT_TEXT)), "the text of Kit parses");
    sdk_build_add_module(b, "_Concurrency");
    check(load_text(b, "_Concurrency", sv_from_cstr(CONCURRENCY_TEXT)), "the text of _Concurrency parses");
    load_headers(b);
    give_generics(b);
    check(sdk_resolve(b), "resolving succeeds");
}

static void test_names(const SdkBuild *b) {
    SdkDeclId outer = find(b, 0, "Kit", "Outer"), mid = find(b, outer, NULL, "Mid"), leaf = find(b, mid, NULL, "Leaf");
    check(outer && mid && leaf, "an extension of a type in an extension is found");
    check(sdk_build_type(b, var_type(b, find(b, leaf, NULL, "me"))) == leaf, "a member type with module selectors");
    check(sdk_build_type(b, var_type(b, find(b, outer, NULL, "viaAlias"))) == mid, "an extension through a typealias");
    check(sdk_build_type(b, var_type(b, find(b, mid, NULL, "t"))) == SDK_NONE, "a parameter of an outer type has no declaration");
    SdkDeclId user = find(b, 0, "Kit", "User"), derived = find(b, 0, "Kit", "Derived");
    SdkDeclId token = find(b, find(b, 0, "Core", "Base"), NULL, "Token");
    check(sdk_build_type(b, var_type(b, find(b, derived, NULL, "token"))) == token, "a nested type of the superclass");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "ours"))) == find(b, 0, "Kit", "Data"), "the own module hides an imported one");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "theirs"))) == find(b, 0, "Core", "Data"), "a selector is not hidden by a type");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "moved"))) == find(b, 0, "Core", "Moved"), "a type that moved");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "through"))->as.metatype.base) == find(b, 0, "Core", "Shape"), "through a re-export");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "inner"))) == find(b, find(b, 0, "Core", "Core"), NULL, "Inner"), "a type with the name of its module");
    check(sdk_build_type(b, var_type(b, find(b, user, NULL, "index"))) == find(b, find(b, 0, "Swift", "Array"), NULL, "Index"), "a member of an array type");
    check(sdk_build_type(b, var_type(b, find(b, find(b, 0, "Kit", "Bag"), NULL, "one"))) == find(b, find(b, 0, "Kit", "Bag"), NULL, "Element"), "a typealias is kept, not looked through");
    check(alias_type(b, find(b, find(b, 0, "Swift", "Array"), NULL, "Element")) && !sdk_build_type(b, alias_type(b, find(b, find(b, 0, "Swift", "Array"), NULL, "Element"))), "a typealias with the name of its parameter");
}

static void test_conformances(const SdkBuild *b) {
    SdkDeclId eq = find(b, 0, "Swift", "Equatable"), hash = find(b, 0, "Swift", "Hashable"), raw = find(b, 0, "Swift", "RawRepresentable");
    SdkDeclId copyable = find(b, 0, "Swift", "Copyable"), sendable = find(b, 0, "Swift", "Sendable"), shape = find(b, 0, "Core", "Shape");
    SdkDeclId i = find(b, 0, "Swift", "Int"), derived = find(b, 0, "Kit", "Derived"), mode = find(b, 0, "Kit", "Mode");
    const SdkConformance *c = conformance(b, i, eq);
    check(c && c->is_implied && c->decl == i, "implied by a stated one");
    check((c = conformance(b, i, hash)) && !c->is_implied, "stated");
    check(conformance(b, derived, find(b, 0, "Swift", "Encodable")) && conformance(b, derived, find(b, 0, "Swift", "Decodable")), "a composition behind a typealias");
    check(b->decls[derived].superclass == find(b, 0, "Core", "Base"), "the superclass");
    check(conformance(b, mode, raw) && conformance(b, mode, hash) && conformance(b, mode, eq), "an enum with a raw type");
    SdkDeclId loaded = find(b, 0, "Kit", "Loaded"), unique = find(b, 0, "Kit", "Unique"), closed = find(b, 0, "Kit", "Closed");
    check(!conformance(b, loaded, eq) && conformance(b, loaded, copyable), "an enum with payloads");
    check(!conformance(b, unique, copyable) && conformance(b, unique, find(b, 0, "Swift", "Escapable")), "a suppressed one");
    check((c = conformance(b, closed, sendable)) && c->is_unavailable, "an unavailable one");
    SdkDeclId optional = find(b, 0, "Swift", "Optional"), tile = find(b, 0, "Kit", "Tile"), holder = find(b, 0, "Kit", "Holder");
    check((c = conformance(b, optional, copyable)) && c->is_conditional && !c->is_implied, "a conditional Copyable");
    check((c = conformance(b, tile, shape)) && c->is_conditional && !c->is_implied, "stated wins over implied");
    check((c = conformance(b, tile, sendable)) && c->is_implied && c->decl == conformance(b, tile, shape)->decl, "implied by the closest one");
    check((c = conformance(b, holder, eq)) && c->is_conditional, "a condition that is not written");
    check((c = conformance(b, holder, find(b, 0, "Swift", "Decodable"))) && !c->is_conditional, "a where clause that only allows more");
    check((c = conformance(b, find(b, 0, "Kit", "Square"), shape)) && !c->is_implied, "protocols that inherit");
    check((c = conformance(b, find(b, 0, "Kit", "Square"), sendable)) && c->is_implied, "protocols that inherit twice");
}

static void test_defaults(const SdkBuild *b) {
    SdkDeclId hash = find(b, 0, "Swift", "Hashable"), encodable = find(b, 0, "Swift", "Encodable");
    check(b->decls[find(b, hash, NULL, "hashValue")].flags & SDK_DECL_HAS_DEFAULT_IMPL, "a requirement with a default");
    check(!(b->decls[find(b, hash, NULL, "hash(into:)")].flags & SDK_DECL_HAS_DEFAULT_IMPL), "a requirement without");
    SdkDeclId first = find(b, encodable, NULL, "encode(_:)");
    check(!(b->decls[first].flags & SDK_DECL_HAS_DEFAULT_IMPL) && (b->decls[first + 1].flags & SDK_DECL_HAS_DEFAULT_IMPL), "told apart by type");
    SdkDeclId ext = b->decls[find(b, 0, "Kit", "Tile")].nominal;
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].kind == DECL_EXTENSION && !b->decls[i].nominal) ext = i;
    check(ext == SDK_NONE, "every extension has its type");
}

static const SdkBuildSignature *signature(const SdkBuild *b, SdkDeclId nominal, const char *name) {
    static const SdkBuildSignature none = { 0 };
    SdkDeclId id = find(b, nominal, "Kit", name);
    return id && b->decls[id].signature ? b->decls[id].signature : &none;
}

static void test_signatures(const SdkBuild *b) {
    SdkDeclId i = find(b, 0, "Swift", "Int"), box = find(b, 0, "Kit", "Box"), maker = find(b, 0, "Kit", "Maker");
    const SdkBuildSignature *s = signature(b, 0, "all(_:x:done:more:tail:)");
    check(s->param_count == 5 && !strcmp(s->params[0].label, "") && !strcmp(s->params[1].label, "x"), "labels");
    if (s->param_count == 5) {
        check(s->params[0].flags == SDK_PARAM_INOUT && s->params[0].nominal == i, "an inout parameter");
        check(s->params[1].optionals == 2 && s->params[1].nominal == i && s->params[1].flags == SDK_PARAM_HAS_DEFAULT, "optionals, also through a typealias");
        check(s->params[2].flags == (SDK_PARAM_FUNCTION | SDK_PARAM_ESCAPING) && s->params[2].function_params == 2, "a function");
        check(s->params[3].flags == SDK_PARAM_EXISTENTIAL && s->params[3].nominal == find(b, 0, "Core", "Shape"), "an existential");
        check(s->params[4].builder == maker && s->params[4].flags == SDK_PARAM_FUNCTION, "a result builder");
    }
    check(s->result.flags == SDK_PARAM_TUPLE && !s->result.nominal, "no result");
    SdkDeclId fold = find(b, 0, "Kit", "fold");
    s = signature(b, 0, "collect(_:)");
    check(fold && s->param_count == 1 && s->params[0].builder == fold, "lowercase builder on a parameter");
    const SdkBuildDecl *req = &b->decls[find(b, find(b, 0, "Kit", "Folded"), NULL, "value()")];
    check(req->attribute_types.count == 1 && req->attribute_types.ids[0] == fold, "lowercase builder on a requirement");
    check(!b->decls[find(b, 0, "Kit", "ordinary()")].attribute_types.count, "a built-in attribute stays built in");
    s = signature(b, box, "init(_:kind:)");
    check(s->result.optionals == 1 && s->result.nominal == box, "a failable initializer");
    check(s->param_count == 2 && s->params[0].flags == SDK_PARAM_GENERIC && s->params[1].flags == (SDK_PARAM_METATYPE | SDK_PARAM_EXISTENTIAL), "a parameter type and a metatype");
    s = signature(b, box, "subscript(i:)");
    check(s->param_count == 1 && !strcmp(s->params[0].label, "") && s->result.flags == SDK_PARAM_GENERIC, "a subscript has no label");
    const SdkBuildDecl *w = &b->decls[find(b, box, NULL, "wrapped")];
    check(w->attribute_types.count == 1 && w->attribute_types.ids[0] == box, "a property wrapper");
    check(b->decls[find(b, 0, "Kit", "Short")].alias_target == find(b, 0, "Kit", "Outer"), "what a typealias stands for");
    check(b->decls[box].flags & SDK_DECL_GENERICS_UNKNOWN && !b->decls[box].generics, "requirements that are not known");
}

static void test_generics(const SdkBuild *b) {
    SdkDeclId p = find(b, 0, "Kit", "Pair"), inside = find(b, p, NULL, "inside"), outside = find(b, p, NULL, "outside");
    const SdkBuildGenerics *g = b->decls[p].generics;
    check(g->requirements[0].decl == find(b, 0, "Swift", "Hashable") && !g->requirements[0].other, "the protocol of a requirement");
    check(sdk_build_type(b, g->requirements[1].other) == find(b, 0, "Swift", "Int"), "the type of a requirement");
    check(b->decls[inside].generics == g, "a member shares the requirements of its type");
    check(b->decls[outside].generics && b->decls[outside].generics->requirement_count == 2, "an extension demands Copyable");
}

static void test_headers(const SdkBuild *b) {
    SdkDeclId uses = find(b, 0, "Other", "Uses");
    check(sdk_build_type(b, var_type(b, find(b, uses, NULL, "bare"))) == find(b, 0, "Head", "plain_t"), "a C type without a module");
    check(sdk_build_type(b, var_type(b, find(b, uses, NULL, "forward"))) == find(b, 0, "Head", "Renamed"), "a class declared forward");
    check(sdk_build_type(b, var_type(b, find(b, uses, NULL, "task"))) == find(b, 0, "_Concurrency", "Task"), "Swift.Task");
    check(sdk_build_type(b, var_type(b, find(b, uses, NULL, "stock"))) == find(b, find(b, 0, "Head", "Renamed"), NULL, "Key"), "a type inside a header type, as the stock compiler names it");
    check(find(b, uses, NULL, "none") && !sdk_build_type(b, var_type(b, find(b, uses, NULL, "none"))), "a C name that nothing declares");
}

static void run_small(void) {
    FILE *report = tmpfile();
    if (!report) { check(false, "a temporary file"); return; }
    SdkBuild b;
    build_small(&b, report);
    test_names(&b);
    test_conformances(&b);
    test_defaults(&b);
    test_signatures(&b);
    test_generics(&b);
    test_headers(&b);
    char line[256], first[256] = "";
    int count = 0;
    rewind(report);
    while (fgets(line, sizeof(line), report)) {
        if (!strstr(line, "\ttype\t")) continue;
        if (count++) printf("also reported: %sbefore: %s", line, first);
        else memcpy(first, line, sizeof(first));
    }
    check(count == 1 && !strcmp(first, "Kit\ttype\tKit.Missing\tthe module has no such type\n"), "one name is reported, with the reason");
    fclose(report);
    sdk_build_free(&b);
}

/* ---- A directory of interfaces ---- */

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static StrView read_file(SdkBuild *b, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return sv_empty();
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *s = arena_alloc(&b->arena, (size_t)n + 1, 1);
    size_t got = fread(s, 1, (size_t)n, f);
    fclose(f);
    s[got] = 0;
    return sv_make(s, (uint32_t)got);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int run_text(const char *dir) {
    setvbuf(stderr, NULL, _IOFBF, 1 << 16);
    SdkBuild b;
    sdk_build_init(&b, dir, "", stderr);
    DIR *d = opendir(dir);
    if (!d) { perror(dir); return 1; }
    char **names = NULL;
    uint32_t n = 0;
    for (struct dirent *e; (e = readdir(d));) {
        char *dot = strstr(e->d_name, ".swiftinterface");
        if (!dot) continue;
        names = realloc(names, (n + 1) * sizeof(*names));
        if (!names) return 2;
        names[n++] = strndup(e->d_name, (size_t)(dot - e->d_name));
    }
    closedir(d);
    if (!n) { printf("%s: no interfaces\n", dir); return 1; }
    if (n) qsort(names, n, sizeof(*names), by_name);
    for (uint32_t i = 0; i < n; i++) sdk_build_add_module(&b, names[i]);
    double t = now_ms();
    for (uint32_t i = 0; i < n; i++) {
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s.swiftinterface", dir, names[i]);
        load_text(&b, names[i], read_file(&b, path));
        free(names[i]);
    }
    free(names);
    double loaded = now_ms();
    bool ok = sdk_resolve(&b);
    printf("%u modules, %u declarations, %u conformances; load %.0f ms, resolve %.0f ms\n", n, b.decl_count - 1,
           b.conformance_count, loaded - t, now_ms() - loaded);
    sdk_build_free(&b);
    return ok ? 0 : 1;
}

#ifdef SDK_RESOLVE_WORK
/* Swift declarations from the extracted data, or with `texts` straight from a directory of interfaces. */
static bool load_swift(SdkBuild *b, SdkModuleId m, const char *texts) {
    if (!texts) {
#ifdef SDK_RESOLVE_SWIFT
        return sdk_load_swift(b, m);
#else
        return sdk_build_fail(b, "built without the loader of Swift modules");
#endif
    }
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s.swiftinterface", texts, b->modules[m].info.name);
    if (access(path, R_OK)) { sdk_build_report(b, m, "module", path, "no such file"); return true; }
    load_text(b, b->modules[m].info.name, read_file(b, path));
    return true;
}

static bool load_work(SdkBuild *b, const char *texts) {
    uint32_t failed = 0;
    if (!sdk_load_modules(b)) return false;
    for (uint32_t m = 1; m < b->module_count; m++)
        if ((b->modules[m].info.flags & SDK_MOD_SWIFT) && !load_swift(b, m, texts)) return false;
    for (uint32_t m = 1; m < b->module_count; m++)
        if ((b->modules[m].info.flags & SDK_MOD_CLANG) && !sdk_load_clang(b, m)) {
            printf("%s\n", b->error);
            failed++;
        }
    b->error[0] = 0;
    if (failed) printf("%u header modules did not load\n", failed);
    return true;
}

/* Writes <out>.report.tsv and <out>.compare.tsv. */
static int run_work(const char *dir, const char *out, const char *texts, bool wrong, const char *known) {
    char path[4096];
    snprintf(path, sizeof(path), "%s.report.tsv", out);
    FILE *report = fopen(path, "w");
    snprintf(path, sizeof(path), "%s.compare.tsv", out);
    FILE *compare = fopen(path, "w");
    if (!report || !compare) { perror(path); return 1; }
    SdkBuild b;
    double t = now_ms();
    bool ok = sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    b.allow_missing = true;
    ok = ok && load_work(&b, texts);
#ifdef SDK_RESOLVE_SWIFT
    ok = ok && sdk_bind_generics(&b);
#endif
    double loaded = now_ms();
    ok = ok && sdk_resolve(&b);
    double done = now_ms();
    if (!ok) printf("failed: %s\n", b.error);
    printf("%u modules, %u declarations, %u conformances; load %.0f ms, resolve %.0f ms\n", b.module_count - 1,
           b.decl_count - 1, b.conformance_count, loaded - t, done - loaded);
    if (ok) ok = compare_all(&b, compare, wrong, known);
    sdk_build_free(&b);
    fclose(report);
    fclose(compare);
    return ok ? 0 : 1;
}
#endif

int main(int argc, char **argv) {
#ifdef SDK_RESOLVE_WORK
    if (argc >= 4 && !strcmp(argv[1], "--work")) return run_work(argv[2], argv[3], argc > 4 ? argv[4] : NULL, false, NULL);
    if (argc == 5 && !strcmp(argv[1], "--known")) return run_work(argv[2], argv[3], NULL, false, argv[4]);
    if (argc == 4 && !strcmp(argv[1], "--wrong")) return run_work(argv[2], argv[3], NULL, true, NULL);
#endif
    if (argc == 3 && !strcmp(argv[1], "--text")) return run_text(argv[2]);
    if (argc != 1) { fprintf(stderr, "usage: %s [--text <dir>]\n", argv[0]); return 2; }
    run_small();
    printf("test_sdk_resolve: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
