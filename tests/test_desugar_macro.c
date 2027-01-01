/* Tests of ds_macros, after macro_expand_file as in the compiler: programs whose macros the reference compiler expands
 * must behave the same as programs with our expansions, and the expansions must have the same text, apart from white
 * space, as those that `swiftc -Xfrontend -dump-macro-expansions` prints (k_dumps).
 *
 * Differences to the dumps that are meant and therefore not compared: the type instead of an initial value for `$x` of
 * a state, `$x` marked as its projection by another macro, and the module selector in `X.Foundation::build_Equal`, which
 * the parser does not keep. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"
#include <ctype.h>

/* What a type checker that knows the declarations of the macros would say. */
static DsMacroAnswer known_macro(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    static const char *const k_state[] = { "SwiftUIMacros.StateMacro" }, *const k_other[] = { "Other.Thing" };
    static const char *const k_mixed[] = { "FoundationMacros.ExpressionMacro", "FoundationMacros.PredicateMacro" };
    static const char *const k_checks[] = { "TestingMacros.RequireMacro", "TestingMacros.NonOptionalRequireMacro" };
    (void)ctx;
    const StrView name = use->name;
    *out = (DsMacroImpls){0};
    if (use->attr && sv_eq_cstr(name, "State")) *out = (DsMacroImpls){ k_state, 1, NULL };
    if (use->pound && sv_eq_cstr(name, "Predicate")) *out = (DsMacroImpls){ k_other, 1, NULL };
    if (use->pound && sv_eq_cstr(name, "either")) *out = (DsMacroImpls){ k_mixed, 2, NULL };
    if (use->pound && sv_eq_cstr(name, "same")) *out = (DsMacroImpls){ k_checks, 2, NULL };
    if (out->count > 0) return DS_MACRO_KNOWN;
    out->why = "nobody can tell";
    return sv_eq_cstr(name, "unclear") ? DS_MACRO_UNKNOWN : DS_MACRO_NONE;
}

static bool wants_macro_facts(const SourceFile *sf) {
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        const AstDecl *d = sf->decls[i];
        if (d->kind != DECL_LET || d->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) continue;
        if (sv_eq_cstr(d->as.var_decl.bindings[0].pattern->as.ident.name, "ds_macro_facts")) return true;
    }
    return false;
}

/* `__dso_handle` is what the compiler's own stages call it; source has to write `#dsohandle`. */
static DsWalk spell_dso_handle(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    AstExpr *e = *slot;
    if (e->kind != EXPR_IDENT || !sv_eq_cstr(e->as.ident.name, "__dso_handle")) return DS_GO;
    *slot = ds_expr((DsCtx *)ctx, EXPR_POUND_EXPR, e->loc);
    (*slot)->as.pound.name = sv_from_cstr("#dsohandle");
    return DS_SKIP;
}

static bool pass(DsCtx *c, SourceFile *sf) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "Program";
    cfg.swift_major = c->swift_major;
    cfg.emit_entry_modify = true;
    macro_expand_file(c->arena, sf, &cfg, &r);
    DsFacts more = *c->facts;
    more.macro_impl = known_macro;
    const DsFacts *facts = c->facts;
    if (wants_macro_facts(sf)) c->facts = &more;
    const bool ok = ds_test_macros(c, sf);
    c->facts = facts;
    const DsVisitor v = { .ctx = c, .expr = spell_dso_handle };
    ds_walk_file(&v, sf);
    return ok;
}

/* ---- Expansions as text ---- */

/* Declarations and expressions that the reference compiler's expansions of a case consist of. Accessors, which the
 * dump has on their own, are put together with the property they belong to. */
typedef struct Dump {
    const char *name;
    const char *text;
} Dump;

static const Dump k_dumps[] = {
    { "state: eager, lazy, optional and initializers",
        "private var _b = SwiftUICore.State<Int>(initialValue: mk(\"b\"))\n"
        "var b: Int = mk(\"b\") {\n"
        "    @storageRestrictions(initializes: _b)\n"
        "    init(initialValue) { _b = SwiftUICore.State(initialValue: initialValue) }\n"
        "    get { _b.wrappedValue }\n"
        "    nonmutating set { _b.wrappedValue = newValue }\n"
        "}\n"
        "private var _w = SwiftUICore.State<Int?>(initialValue: nil)\n"
        "private var __p = SwiftUICore.State._makeStorage({ mk(\"p\") as Int })\n"
        "private var p: Int {\n"
        "    get { __p.wrappedValue }\n"
        "    nonmutating set { __p.wrappedValue = newValue }\n"
        "}\n" },
    { "state: access levels and modifiers",
        "private var _a = SwiftUICore.State<Int>(initialValue: 1)\n"
        "private var __b = SwiftUICore.State._makeStorage(({\n"
        "    let value: String = \"b\"\n"
        "    return value\n"
        "}))\n"
        "private var _c = SwiftUICore.State<[Int]>(initialValue: [mk(\"c\")])\n"
        "private var _d = SwiftUICore.State<Double?>(initialValue: 2.5)\n" },
    { "state: no default value",
        "private var _h: SwiftUICore.State<Int>\n"
        "private var _i: SwiftUICore.State<String>\n" },
    { "state: arguments with types",
        "private var _g = SwiftUICore.State<Int>(initialValue: 8)\n"
        "private var __f = SwiftUICore.State._makeStorage(({\n"
        "    let value: Int = 7\n"
        "    return value\n"
        "}))\n" },
    { "task local: values and scopes",
        "nonisolated static let $a = TaskLocal(wrappedValue: 1)\n"
        "nonisolated static let $b: TaskLocal<String?> = TaskLocal(wrappedValue: nil)\n"
        "public nonisolated static let $c: TaskLocal<Int> = TaskLocal(wrappedValue: 3)\n"
        "private nonisolated static let $d: TaskLocal<[Int]> = TaskLocal(wrappedValue: [1])\n"
        "static var a: Int { get { $a.get() } }\n"
        "nonisolated static let $g: TaskLocal<Int?> = TaskLocal(wrappedValue: nil)\n" },
    { "task local: global variables, classes and actors",
        "nonisolated let $g = TaskLocal(wrappedValue: 1)\n"
        "private nonisolated let $g2: TaskLocal<Int?> = TaskLocal(wrappedValue: nil)\n" },
    { "predicate: comparisons and logic",
        "Foundation.Predicate<P>({\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_Arg($0),\n"
        "            keyPath: \\.n\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(1)\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Conjunction(\n"
        "        lhs: PredicateExpressions.build_Disjunction(\n"
        "            lhs: PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.b\n"
        "            ),\n"
        "            rhs: PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.c\n"
        "            )\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_Arg(a),\n"
        "            keyPath: \\.b\n"
        "        )\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    return PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_Arg(a),\n"
        "            keyPath: \\.b\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(true)\n"
        "    )\n"
        "})\n" },
    { "predicate: arithmetic and literals",
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_Arithmetic(\n"
        "            lhs: PredicateExpressions.build_Arithmetic(\n"
        "                lhs: PredicateExpressions.build_Arithmetic(\n"
        "                    lhs: PredicateExpressions.build_KeyPath(\n"
        "                        root: PredicateExpressions.build_Arg(a),\n"
        "                        keyPath: \\.n\n"
        "                    ),\n"
        "                    rhs: PredicateExpressions.build_Arg(1),\n"
        "                    op: .add\n"
        "                ),\n"
        "                rhs: PredicateExpressions.build_Arg(2),\n"
        "                op: .multiply\n"
        "            ),\n"
        "            rhs: PredicateExpressions.build_Arg(3),\n"
        "            op: .subtract\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arithmetic(\n"
        "            lhs: PredicateExpressions.build_UnaryMinus(\n"
        "                PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg(a),\n"
        "                    keyPath: \\.n\n"
        "                )\n"
        "            ),\n"
        "            rhs: PredicateExpressions.build_Arg(2),\n"
        "            op: .add\n"
        "        )\n"
        "    )\n"
        "})\n" },
    { "predicate: optionals",
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_flatMap(\n"
        "            PredicateExpressions.build_flatMap(\n"
        "                PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg(a),\n"
        "                    keyPath: \\.oq\n"
        "                )\n"
        "            ) {\n"
        "                PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg($0),\n"
        "                    keyPath: \\.r\n"
        "                )\n"
        "            }\n"
        "        ) {\n"
        "            PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg($0),\n"
        "                keyPath: \\.z\n"
        "            )\n"
        "        },\n"
        "        rhs: PredicateExpressions.build_Arg(1)\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_ForcedUnwrap(\n"
        "                PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg(a),\n"
        "                    keyPath: \\.oq\n"
        "                )\n"
        "            ),\n"
        "            keyPath: \\.x\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(1)\n"
        "    )\n"
        "})\n" },
    { "predicate: collections and strings",
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_filter(\n"
        "                PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg(a),\n"
        "                    keyPath: \\.arr\n"
        "                )\n"
        "            ) {\n"
        "                PredicateExpressions.build_Comparison(\n"
        "                    lhs: PredicateExpressions.build_Arg($0),\n"
        "                    rhs: PredicateExpressions.build_Arg(1),\n"
        "                    op: .greaterThan\n"
        "                )\n"
        "            },\n"
        "            keyPath: \\.count\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(1)\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Equal(\n"
        "        lhs: PredicateExpressions.build_subscript(\n"
        "            PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.d\n"
        "            ),\n"
        "            PredicateExpressions.build_Arg(\"y\"),\n"
        "            default: PredicateExpressions.build_Arg(3)\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(3)\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_contains(\n"
        "        PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_Arg(a),\n"
        "            keyPath: \\.arr\n"
        "        ),\n"
        "        where: { (x: PredicateExpressions.Variable<Int>) in\n"
        "            PredicateExpressions.build_Equal(\n"
        "                lhs: PredicateExpressions.build_Arg(x),\n"
        "                rhs: PredicateExpressions.build_KeyPath(\n"
        "                    root: PredicateExpressions.build_Arg(a),\n"
        "                    keyPath: \\.n\n"
        "                )\n"
        "            )\n"
        "        }\n"
        "    )\n"
        "})\n" },
    { "predicate: conditions and casts",
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_NilCoalesce(\n"
        "        lhs: PredicateExpressions.build_flatMap(\n"
        "            PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.o\n"
        "            )\n"
        "        ) { o in\n"
        "            PredicateExpressions.build_Equal(\n"
        "                lhs: PredicateExpressions.build_Arg(o),\n"
        "                rhs: PredicateExpressions.build_Arg(1)\n"
        "            )\n"
        "        },\n"
        "        rhs: PredicateExpressions.build_Arg(false)\n"
        "    )\n"
        "})\n"
        "Foundation.Predicate<P>({ a in\n"
        "    PredicateExpressions.build_Conditional(\n"
        "        PredicateExpressions.build_Conjunction(\n"
        "            lhs: PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.b\n"
        "            ),\n"
        "            rhs: PredicateExpressions.build_KeyPath(\n"
        "                root: PredicateExpressions.build_Arg(a),\n"
        "                keyPath: \\.c\n"
        "            )\n"
        "        ),\n"
        "        PredicateExpressions.build_Arg(true),\n"
        "        PredicateExpressions.build_Arg(false)\n"
        "    )\n"
        "})\n" },
    { "expression: values",
        "Foundation.Expression<P, Int>({\n"
        "    PredicateExpressions.build_Arithmetic(\n"
        "        lhs: PredicateExpressions.build_KeyPath(\n"
        "            root: PredicateExpressions.build_Arg($0),\n"
        "            keyPath: \\.n\n"
        "        ),\n"
        "        rhs: PredicateExpressions.build_Arg(1),\n"
        "        op: .add\n"
        "    )\n"
        "})\n" },
    { "model: attributes, relationships and a store",
        "private var _$backingData: any SwiftData.BackingData<Owner> = Owner.createBackingData()\n"
        "public var persistentBackingData: any SwiftData.BackingData<Owner> {\n"
        "    get { return _$backingData }\n"
        "    set { _$backingData = newValue }\n"
        "}\n"
        "class var schemaMetadata: [SwiftData.Schema.PropertyMetadata] {\n"
        "  return [\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"name\", keypath: \\Owner.name, defaultValue: nil, metadata: SwiftData.Schema.Attribute(.unique)),\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"age\", keypath: \\Owner.age, defaultValue: 3, metadata: nil),\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"nick\", keypath: \\Owner.nick, defaultValue: nil, metadata: nil),\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"pets\", keypath: \\Owner.pets, defaultValue: [], metadata: SwiftData.Schema.Relationship(deleteRule: .cascade, inverse: \\Pet.owner)),\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"kind\", keypath: \\Owner.kind, defaultValue: Kind.b, metadata: SwiftData.Schema.Attribute(originalName: \"k\"))\n"
        "  ]\n"
        "}\n"
        "init(backingData: any SwiftData.BackingData<Owner>) {\n"
        "  _name = _SwiftDataNoType()\n"
        "  _age = _SwiftDataNoType()\n"
        "  _nick = _SwiftDataNoType()\n"
        "  _pets = _SwiftDataNoType()\n"
        "  _kind = _SwiftDataNoType()\n"
        "  self.persistentBackingData = backingData\n"
        "}\n"
        "required init(backingData: any SwiftData.BackingData<Pet>) {\n"
        "  _tag = _SwiftDataNoType()\n"
        "  _owner = _SwiftDataNoType()\n"
        "  self.persistentBackingData = backingData\n"
        "}\n"
        "private let _$observationRegistrar = Observation.ObservationRegistrar()\n"
        "internal nonisolated func access<_M>(\n"
        "    keyPath: KeyPath<Owner, _M>\n"
        ") {\n"
        "  _$observationRegistrar.access(self, keyPath: keyPath)\n"
        "}\n"
        "internal nonisolated func withMutation<_M, _MR>(\n"
        "  keyPath: KeyPath<Owner, _M>,\n"
        "  _ mutation: () throws -> _MR\n"
        ") rethrows -> _MR {\n"
        "  try _$observationRegistrar.withMutation(of: self, keyPath: keyPath, mutation)\n"
        "}\n"
        "struct _SwiftDataNoType {\n"
        "}\n"
        "private var _name: _SwiftDataNoType\n"
        "private var _age: _SwiftDataNoType = _SwiftDataNoType()\n"
        "private var _nick: _SwiftDataNoType?\n"
        "var age: Int = 3 {\n"
        "    @storageRestrictions(accesses: _$backingData, initializes: _age)\n"
        "    init(initialValue) {\n"
        "        _$backingData.setValue(forKey: \\.age, to: initialValue)\n"
        "        _age = _SwiftDataNoType()\n"
        "    }\n"
        "    get {\n"
        "        _$observationRegistrar.access(self, keyPath: \\.age)\n"
        "        return self.getValue(forKey: \\.age)\n"
        "    }\n"
        "    set {\n"
        "        _$observationRegistrar.withMutation(of: self, keyPath: \\.age) {\n"
        "            self.setValue(forKey: \\.age, to: newValue)\n"
        "        }\n"
        "    }\n"
        "}\n"
        "extension Owner: nonisolated SwiftData.PersistentModel {\n"
        "}\n"
        "extension Owner: nonisolated Observation.Observable {\n"
        "}\n"
        "@available(swift, deprecated: 5.9, message: \"PersistentModels are not Sendable, consider utilizing a ModelActor or use Owner's persistentModelID instead\")\n"
        "@available(*, unavailable, message: \"PersistentModels are not Sendable, consider utilizing a ModelActor or use Owner's persistentModelID instead\")\n"
        "extension Owner: Sendable {\n"
        "}\n" },
    { "model: nested, public, unique and index",
        "public class var schemaMetadata: [SwiftData.Schema.PropertyMetadata] {\n"
        "  let storedProperties = [\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"x\", keypath: \\C.x, defaultValue: 0, metadata: nil),\n"
        "    SwiftData.Schema.PropertyMetadata(name: \"y\", keypath: \\C.y, defaultValue: 1, metadata: nil)\n"
        "  ]\n"
        "  var otherProperties = [SwiftData.Schema.PropertyMetadata]()\n"
        "  if #available(macOS 15, iOS 18, tvOS 18, watchOS 11, visionOS 2, *) {\n"
        "    otherProperties.append(\n"
        "      SwiftData.Schema.PropertyMetadata(name: \"SwiftData.Schema.Index\", keypath: \\SwiftData.Schema.encodingVersion, defaultValue: nil, metadata: SwiftData.Schema.Index<C>([\\.x])))\n"
        "  }\n"
        "  if #available(macOS 15, iOS 18, tvOS 18, watchOS 11, visionOS 2, *) {\n"
        "    otherProperties.append(\n"
        "      SwiftData.Schema.PropertyMetadata(name: \"SwiftData.Schema.Unique\", keypath: \\SwiftData.Schema.encodingVersion, defaultValue: nil, metadata: SwiftData.Schema.Unique<C>([\\.x], [\\.x, \\.y])))\n"
        "  }\n"
        "  return storedProperties + otherProperties\n"
        "}\n"
        "required public init(backingData: any SwiftData.BackingData<C>) {\n"
        "  _x = _SwiftDataNoType()\n"
        "  _y = _SwiftDataNoType()\n"
        "  self.persistentBackingData = backingData\n"
        "}\n"
        "extension V1.Item: nonisolated SwiftData.PersistentModel {\n"
        "}\n" },
    { "model actor",
        "nonisolated let modelExecutor: any SwiftData.ModelExecutor\n"
        "nonisolated let modelContainer: SwiftData.ModelContainer\n"
        "init(modelContainer: SwiftData.ModelContainer) {\n"
        "    let modelContext = ModelContext(modelContainer)\n"
        "    self.modelExecutor = DefaultSerialModelExecutor(modelContext: modelContext)\n"
        "    self.modelContainer = modelContainer\n"
        "}\n"
        "extension Store: SwiftData.ModelActor {\n"
        "}\n" },
    { "query",
        "private(set) var _a: SwiftData.Query<[B].Element, [B]> = .init()\n"
        "private(set) var _c: SwiftData.Query<[B].Element, [B]> = .init(sort: \\B.x)\n"
        "private(set) var _e: SwiftData.Query<[B].Element, [B]> = .init(sort: \\B.x, order: .reverse, animation: .default)\n"
        "private(set) var _f: SwiftData.Query<[B].Element, [B]> = .init(FetchDescriptor<B>())\n"
        "var a: [B] { get { _a.wrappedValue } }\n" },
    { "generable: struct",
        "nonisolated static var generationSchema: FoundationModels.GenerationSchema {\n"
        "    FoundationModels.GenerationSchema(\n"
        "        type: Self.self,\n"
        "        properties: [\n"
        "            FoundationModels.GenerationSchema.Property(name: \"a\", type: Int.self),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"b\", description: \"bb\", type: String.self),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"c\", description: \"c\", type: [String].self, guides: [.count(3)]),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"d\", type: Int.self, guides: [.range(1 ... 3)]),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"e\", type: Double?.self),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"h\", type: Int.self)\n"
        "        ]\n"
        "    )\n"
        "}\n"
        "nonisolated var generatedContent: GeneratedContent {\n"
        "    let explicitNil = false\n"
        "    var properties = [(name: String, value: any ConvertibleToGeneratedContent)]()\n"
        "    addProperty(name: \"a\", value: self.a)\n"
        "    addProperty(name: \"b\", value: self.b)\n"
        "    addProperty(name: \"c\", value: self.c)\n"
        "    addProperty(name: \"d\", value: self.d)\n"
        "    addProperty(name: \"e\", value: self.e)\n"
        "    addProperty(name: \"h\", value: self.h)\n"
        "    return GeneratedContent(\n"
        "        properties: properties,\n"
        "        uniquingKeysWith: { _, second in\n"
        "            second\n"
        "        }\n"
        "    )\n"
        "    func addProperty(name: String, value: some Generable) {\n"
        "      properties.append((name: name, value: value))\n"
        "    }\n"
        "    func addProperty(name: String, value: (some Generable)?) {\n"
        "      if explicitNil || value != nil {\n"
        "        properties.append((name: name, value: value))\n"
        "      }\n"
        "    }\n"
        "}\n"
        "nonisolated struct PartiallyGenerated: Identifiable, nonisolated FoundationModels.ConvertibleFromGeneratedContent, Equatable {\n"
        "    var id: GenerationID\n"
        "    var a: Int.PartiallyGenerated?\n"
        "    var b: String.PartiallyGenerated?\n"
        "    var c: [String].PartiallyGenerated?\n"
        "    var d: Int.PartiallyGenerated?\n"
        "    var e: Double?.PartiallyGenerated?\n"
        "    var h: Int.PartiallyGenerated?\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        self.id = content.id ?\? GenerationID()\n"
        "        self.a = try content.value(forProperty: \"a\")\n"
        "        self.b = try content.value(forProperty: \"b\")\n"
        "        self.c = try content.value(forProperty: \"c\")\n"
        "        self.d = try content.value(forProperty: \"d\")\n"
        "        self.e = try content.value(forProperty: \"e\")\n"
        "        self.h = try content.value(forProperty: \"h\")\n"
        "    }\n"
        "}\n"
        "extension A: nonisolated FoundationModels.Generable {\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        self.a = try content.value(forProperty: \"a\")\n"
        "        self.b = try content.value(forProperty: \"b\")\n"
        "        self.c = try content.value(forProperty: \"c\")\n"
        "        self.d = try content.value(forProperty: \"d\")\n"
        "        self.e = try content.value(forProperty: \"e\")\n"
        "        self.h = try content.value(forProperty: \"h\")\n"
        "    }\n"
        "}\n"
        "nonisolated public static var generationSchema: FoundationModels.GenerationSchema {\n"
        "    FoundationModels.GenerationSchema(\n"
        "        type: Self.self,\n"
        "        description: \"dd\",\n"
        "        properties: [\n"
        "            FoundationModels.GenerationSchema.Property(name: \"x\", type: A.self),\n"
        "            FoundationModels.GenerationSchema.Property(name: \"y\", type: Int?.self)\n"
        "        ]\n"
        "    )\n"
        "}\n" },
    { "generable: enums",
        "extension Outer.C: nonisolated FoundationModels.Generable {\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        let rawValue = try content.value(String.self)\n"
        "        switch rawValue {\n"
        "        case \"x\":\n"
        "            self = .x\n"
        "        case \"y\":\n"
        "            self = .y\n"
        "        case \"z\":\n"
        "            self = .z\n"
        "        default:\n"
        "            if #available(iOS 27.0, macOS 27.0, visionOS 27.0, *) {\n"
        "                throw FoundationModels.GeneratedContent.ParsingError(rawContent: content.jsonString, debugDescription: \"Unexpected value \\\"\\(rawValue)\\\" for \\(Self.self)\")\n"
        "            } else {\n"
        "                throw FoundationModels.LanguageModelSession.GenerationError.decodingFailure(FoundationModels.LanguageModelSession.GenerationError.Context(debugDescription: \"Unexpected value \\\"\\(rawValue)\\\" for \\(Self.self)\"))\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "nonisolated var generatedContent: GeneratedContent {\n"
        "    switch self {\n"
        "    case .x:\n"
        "        \"x\".generatedContent\n"
        "    case .y:\n"
        "        \"y\".generatedContent\n"
        "    case .z:\n"
        "        \"z\".generatedContent\n"
        "    }\n"
        "}\n"
        "extension R: nonisolated FoundationModels.Generable {\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        let rawValue = try content.value(String.self)\n"
        "        if let value = Self(rawValue: rawValue) {\n"
        "            self = value\n"
        "        } else {\n"
        "            if #available(iOS 27.0, macOS 27.0, visionOS 27.0, *) {\n"
        "                throw FoundationModels.GeneratedContent.ParsingError(rawContent: content.jsonString, debugDescription: \"Unexpected rawValue \\\"\\(rawValue)\\\" for \\(Self.self)\")\n"
        "            } else {\n"
        "                throw FoundationModels.LanguageModelSession.GenerationError.decodingFailure(FoundationModels.LanguageModelSession.GenerationError.Context(debugDescription: \"Unexpected rawValue \\\"\\(rawValue)\\\" for \\(Self.self)\"))\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "nonisolated static var generationSchema: FoundationModels.GenerationSchema {\n"
        "    FoundationModels.GenerationSchema(type: Self.self, description: \"raw\", anyOf: [x.rawValue, y.rawValue])\n"
        "}\n"
        "nonisolated var generatedContent: GeneratedContent {\n"
        "    rawValue.generatedContent\n"
        "}\n" },
    { "generable: copied conformances and an own id",
        "nonisolated struct PartiallyGenerated: Identifiable, nonisolated FoundationModels.ConvertibleFromGeneratedContent, Hashable, Equatable {\n"
        "    var id: GenerationID\n"
        "    var a: Int.PartiallyGenerated?\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        self.id = content.id ?\? GenerationID()\n"
        "        self.a = try content.value(forProperty: \"a\")\n"
        "    }\n"
        "}\n"
        "nonisolated struct PartiallyGenerated: nonisolated FoundationModels.ConvertibleFromGeneratedContent {\n"
        "    var id: String.PartiallyGenerated?\n"
        "    var n: Int.PartiallyGenerated?\n"
        "    nonisolated init(_ content: FoundationModels.GeneratedContent) throws {\n"
        "        self.id = try content.value(forProperty: \"id\")\n"
        "        self.n = try content.value(forProperty: \"n\")\n"
        "    }\n"
        "}\n" },
};

typedef struct Printed {
    DsCtx *c;
    DsVec texts;
    const char *why;
} Printed;

/* Without white space, and with `$x` spelled as in the parsed dump. */
static char *squeeze(DsCtx *c, const char *text) {
    size_t len = strlen(text), n = 0;
    char *out = (char *)arena_alloc(c->arena, len * 4 + 1, 1);
    for (size_t i = 0; i < len; i++) {
        if (strchr(" \t\n", text[i])) continue;
        const bool in_name = i > 0 && (isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_');
        if (text[i] == '$' && !in_name && isalpha((unsigned char)text[i + 1])) {
            memcpy(out + n, "dlr_", 4);
            n += 4;
        } else {
            out[n++] = text[i];
        }
    }
    out[n] = '\0';
    return out;
}

static DsWalk print_each_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Printed *p = (Printed *)ctx;
    const DsPrintOptions o = { .keep_dollar = true };
    const char *why = NULL, *text = ds_print_decl(p->c->arena, *slot, &o, &why);
    if (text) ds_push(p->c, &p->texts, squeeze(p->c, text));
    else p->why = why;
    return DS_GO;
}

static DsWalk print_each_call(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Printed *p = (Printed *)ctx;
    const DsPrintOptions o = { .keep_dollar = true };
    const char *why = NULL;
    if ((*slot)->kind != EXPR_CALL) return DS_GO;
    const char *text = ds_print_expr(p->c->arena, *slot, &o, &why);
    if (text) ds_push(p->c, &p->texts, squeeze(p->c, text));
    return DS_GO;
}

/* The dump as a file: members get a type around them, and names that source may not declare another spelling. */
static SourceFile *parse_dump(DsCtx *c, const char *text) {
    const size_t len = strlen(text);
    const size_t cap = len * 4 + 64;
    char *src = (char *)arena_alloc(c->arena, cap, 1);
    size_t n = (size_t)snprintf(src, cap, "class Members {\n");
    const bool file = strncmp(text, "Foundation.", 11) == 0 || strncmp(text, "nonisolated let $g ", 19) == 0;
    if (file) n = 0;
    for (size_t i = 0; i < len; i++) {
        const bool in_name = i > 0 && (isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_');
        const bool line = i == 0 || text[i - 1] == '\n';
        /* extensions are not members: end the type and begin another one after them */
        if (!file && line && (strncmp(text + i, "extension ", 10) == 0 || strncmp(text + i, "@available(swift", 16) == 0)) {
            const char *end = strstr(text + i, "\n}\n");
            n += (size_t)snprintf(src + n, cap - n, "}\n%.*sclass Members {\n", (int)(end + 3 - (text + i)), text + i);
            i = (size_t)(end + 2 - text);
            continue;
        }
        if (text[i] == '$' && !in_name && isalpha((unsigned char)text[i + 1])) {
            memcpy(src + n, "dlr_", 4);
            n += 4;
        } else {
            src[n++] = text[i];
        }
    }
    snprintf(src + n, cap - n, "%s", file ? "" : "}\n");
    return ds_parse_or_report(c->arena, src, "the dump");
}

static bool find_text(Printed *p, const char *want, const char **why) {
    for (uint32_t i = 0; i < p->texts.count; i++) {
        if (strcmp((const char *)p->texts.items[i], want) == 0) return true;
    }
    *why = want;
    return false;
}

/* Every declaration of the dump is in the tree, with the same text. */
static bool compare_with_dump(DsCtx *c, SourceFile *sf, const char *dump, const char **why) {
    Printed ours = { .c = c };
    const DsVisitor v = { .ctx = &ours, .decl = print_each_decl, .expr = print_each_call };
    ds_walk_file(&v, sf);
    SourceFile *wanted = parse_dump(c, dump);
    if (!wanted) return false;
    const DsPrintOptions o = { .keep_dollar = true };
    uint32_t compared = 0;
    for (uint32_t i = 0; i < wanted->decl_count; i++) {
        AstDecl *d = wanted->decls[i], *const *list = &d;
        uint32_t count = 1;
        if (d->kind == DECL_CLASS && sv_eq_cstr(d->as.type_decl.name.name, "Members")) {
            list = d->as.type_decl.members;
            count = d->as.type_decl.member_count;
        }
        for (uint32_t j = 0; j < count; j++, compared++) {
            const char *text = list[j]->kind == DECL_STMT ? ds_print_expr(c->arena, list[j]->as.stmt_decl.stmt->as.expr, &o, why)
                                                          : ds_print_decl(c->arena, list[j], &o, why);
            if (!text || !find_text(&ours, squeeze(c, text), why)) return false;
        }
    }
    *why = "the dump is empty";
    return compared > 0;
}

#define DUMP_CHECK(n) \
    static bool dump_##n(DsCtx *c, SourceFile *sf, const char *text, const char **why) { \
        (void)text; \
        return compare_with_dump(c, sf, k_dumps[n].text, why); \
    }
DUMP_CHECK(0)
DUMP_CHECK(1)
DUMP_CHECK(2)
DUMP_CHECK(3)
DUMP_CHECK(4)
DUMP_CHECK(5)
DUMP_CHECK(6)
DUMP_CHECK(7)
DUMP_CHECK(8)
DUMP_CHECK(9)
DUMP_CHECK(10)
DUMP_CHECK(11)
DUMP_CHECK(12)
DUMP_CHECK(13)
DUMP_CHECK(14)
DUMP_CHECK(15)
DUMP_CHECK(16)
DUMP_CHECK(17)
DUMP_CHECK(18)

static const DsCase k_cases[] = {
    { .name = "state: eager, lazy, optional and initializers", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "struct V {\n"
        "  @State var b: Int = mk(\"b\")\n"
        "  @State var w: Int?\n"
        "  let q: Int\n"
        "  @State private var p = mk(\"p\") as Int\n"
        "  func show() { print(b, w as Any, q, p, Mirror(reflecting: self).children.map { $0.label ?\? \"\" }) }\n"
        "}\n"
        "extension V {\n"
        "  init(z: Int) { q = z; _p = State(initialValue: z) }\n"
        "  init(y: Int) { q = y; b = 8 }\n"
        "}\n"
        "V(q: 1).show()\n"
        "V(b: 5, w: 4, q: 1).show()\n"
        "V(z: 9).show()\n"
        "V(y: 9).show()\n"
        "print(MemoryLayout<V>.size)\n",
      .has = { "_makeStorage", "storageRestrictions" }, .hasnt = { "@State" }, .opt = true, .check = dump_0 },
    { .name = "state: access levels and modifiers", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "public struct V {\n"
        "  @State public var a: Int = 1\n"
        "  @State fileprivate var b: String = \"b\"\n"
        "  @State private(set) var c: [Int] = [mk(\"c\")]\n"
        "  @State internal var d: Double? = 2.5\n"
        "  @State var e: Bool = true\n"
        "  @available(macOS 15, *) @State var f: Int = 6\n"
        "  @State nonisolated private var g: Int = mk(\"g\")\n"
        "  func show() { print(a, b, c, d as Any, e, f, g); print(type(of: $a), type(of: $b), type(of: $c), type(of: $g)) }\n"
        "}\n"
        "V().show(); V(a: 7).show()\n",
      .check = dump_1 },
    { .name = "state: no default value", .src =
        "import SwiftUI\n"
        "\n"
        "struct V {\n"
        "  @State var h: Int\n"
        "  @State private var i: String\n"
        "  init(h: Int, i: String) { self.h = h; self.i = i }\n"
        "  init(s: Int) { _h = State(initialValue: s); _i = State(wrappedValue: \"s\") }\n"
        "  func show() { print(h, i, $h.wrappedValue, $i.wrappedValue) }\n"
        "}\n"
        "V(h: 1, i: \"x\").show()\n"
        "V(s: 2).show()\n"
        "struct M { @State var h: Int; var k = 2 }\n"
        "print(M(h: 4).h, M(h: 4, k: 3).k)\n",
      .check = dump_2 },
    { .name = "state: private values are made late", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "struct V {\n"
        "  @State private var a: Int = mk(\"a\")\n"
        "  @State private var n: Int?\n"
        "  @State private var l: Int! = mk(\"l\")\n"
        "  init() {}\n"
        "  init(a: Int) { self.init(); _a = State(initialValue: a) }\n"
        "  init(n: Int?) { _n = .init(initialValue: n) }\n"
        "  func show() { print(\"show\"); print(a, n as Any, l as Any); print(_a.wrappedValue, $n.wrappedValue as Any) }\n"
        "}\n"
        "let v = V(); print(\"made\"); v.show(); v.show()\n"
        "V(a: 4).show()\n"
        "V(n: 5).show()\n",
      .opt = true },
    { .name = "state refused: argument without a type", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "struct V { @State(initialValue: mk(\"f\")) private var f }\n",
      .refuse = "annotation is missing", .skip_original = true },
    { .name = "state: arguments with types", .src =
        "import SwiftUI\n"
        "\n"
        "struct V {\n"
        "  @State(initialValue: 7) private var f: Int\n"
        "  @State(initialValue: 8) var g: Int\n"
        "  @State(initialValue: \"x\") private var i: String\n"
        "  func show() { print(f, g, i) }\n"
        "}\n"
        "V().show()\n"
        "V(g: 3).show()\n",
      .check = dump_3 },
    { .name = "state: names in backticks and names of the expansion", .src =
        "import SwiftUI\n"
        "\n"
        "let initialValue = 3\n"
        "let value = 4\n"
        "struct V {\n"
        "  @State var `default`: Int = 1\n"
        "  @State private var `in` = 2\n"
        "  @State private var c: Int = initialValue\n"
        "  @State private var d: Int = value\n"
        "  func show() { print(`default`, `in`, c, d, $default.wrappedValue) }\n"
        "}\n"
        "V().show()\n"
        "V(default: 5).show()\n" },
    { .name = "state: types that follow from the value", .src =
        "import SwiftUI\n"
        "\n"
        "struct P: Equatable { var x = 1; init(x: Int = 1) { self.x = x } }\n"
        "enum E { case a, b }\n"
        "struct V {\n"
        "  @State var a = -1\n"
        "  @State var b = 1.5\n"
        "  @State var c = [\"a\", \"b\"]\n"
        "  @State var d = [\"k\": 1]\n"
        "  @State var e = P(x: 3)\n"
        "  @State var f = E.b\n"
        "  @State var g = [[1], [2, 3]]\n"
        "  @State var h = [Int]()\n"
        "  @State var i = \"\\(1)\"\n"
        "  @State private var j = (true)\n"
        "  @State private var k = P()\n"
        "  @State var l = 3 as UInt8\n"
        "  func show() { print(a, b, c, d, e, f, g, h, i, j, k, l); print(type(of: l), type(of: h)) }\n"
        "}\n"
        "V().show()\n",
      .mode = 56 },
    { .name = "state: class, enum, extension and nested types", .src =
        "import SwiftUI\n"
        "\n"
        "struct Outer {\n"
        "  struct In { @State var a = 1; @State private var b = 2; func s() -> Int { a + b } }\n"
        "  class K { @State var c = 3; @State private var d = \"d\"; func s() -> String { \"\\(c)\\(d)\" } }\n"
        "}\n"
        "extension Outer { struct Ex { @State private var z = 2; var w = 1; func s() -> Int { z + w } } }\n"
        "func local() { struct L { @State var q = 1; @State private var r = 1; func s() -> Int { q + r } }; print(L().s()) }\n"
        "print(Outer.In().s(), Outer.K().s(), Outer.Ex().s())\n"
        "local()\n" },
    { .name = "state: static property", .src =
        "import SwiftUI\n"
        "\n"
        "@MainActor struct V { @State static var a: Int = 1; @State static var o: String? }\n"
        "MainActor.assumeIsolated { print(V.a, V.o as Any, V.$a.wrappedValue) }\n" },
    { .name = "state: generic type", .src =
        "import SwiftUI\n"
        "\n"
        "struct V<T: Equatable> {\n"
        "  @State var x: T\n"
        "  @State private var y: T?\n"
        "  @State var z: [T] = []\n"
        "  func show() { print(x, y as Any, z, x == y) }\n"
        "}\n"
        "V(x: 1).show()\n"
        "V(x: \"a\", z: [\"b\"]).show()\n" },
    { .name = "state: a view with bindings", .src =
        "import SwiftUI\n"
        "\n"
        "struct Row: View { @Binding var on: Bool; var body: some View { Toggle(\"x\", isOn: $on) } }\n"
        "struct V: View {\n"
        "  @State private var on = false\n"
        "  @State private var text = \"\"\n"
        "  @State var list = [1, 2]\n"
        "  var body: some View { VStack { Row(on: $on); TextField(\"t\", text: $text); ForEach(list, id: \\.self) { Text(\"\\($0)\") } } }\n"
        "}\n"
        "MainActor.assumeIsolated { print(type(of: V().body)) }\n",
      .refuse = "'@Binding' may be a macro" },
    { .name = "state: shown by a view", .src =
        "import SwiftUI\n"
        "\n"
        "struct V: View {\n"
        "  @State private var on = false\n"
        "  @State private var text = \"abc\"\n"
        "  @State var list = [1, 2]\n"
        "  var body: some View {\n"
        "    print(\"body\", on, text, list, $text.wrappedValue)\n"
        "    return VStack { Toggle(\"x\", isOn: $on); TextField(\"t\", text: $text); Text(\"\\(list.count)\").onAppear { on = true } }\n"
        "  }\n"
        "}\n"
        "MainActor.assumeIsolated {\n"
        "  let r = ImageRenderer(content: V())\n"
        "  r.render { size, _ in print(size.width > 0) }\n"
        "}\n" },
    { .name = "state: qualified name and an own type State", .src =
        "import SwiftUI\n"
        "\n"
        "struct V { private enum State { case a }; @State var x = 1; private var s = State.a; func show() { print(x, s) } ; init() {} }\n"
        "struct W { @SwiftUI.State var y = 2; @SwiftUI.State private var z = 3; func show() { print(y, z) } }\n"
        "V().show(); W().show()\n" },
    { .name = "state: a local variable uses the wrapper", .src =
        "import SwiftUI\n"
        "\n"
        "func f() { @State var b = 1; print(b) }\n"
        "f()\n",
      .untouched = true },
    { .name = "state: closures and functions as values", .src =
        "import SwiftUI\n"
        "\n"
        "struct V {\n"
        "  @State var f: (Int) -> Int = { $0 + 1 }\n"
        "  @State private var g: () -> String = { let x = \"g\"; return x }\n"
        "  @State private var t: (a: Int, String) = (a: 1, \"t\")\n"
        "  func show() { print(f(1), g(), t.a, t.1) }\n"
        "}\n"
        "V().show()\n" },
    { .name = "state refused: argument for an optional", .src =
        "import SwiftUI\n"
        "struct V { @State(initialValue: 1) var x: Int? }\n",
      .refuse = "starts as nil", .skip_original = true },
    { .name = "state refused: wrappedValue", .src =
        "import SwiftUI\n"
        "struct V { @State(wrappedValue: 1) var x: Int }\n",
      .refuse = "unknown arguments", .skip_original = true },
    { .name = "state: common annotations", .src =
        "import SwiftUI\n"
        "\n"
        "enum Kind { case a, b }\n"
        "struct V: View {\n"
        "  @State private var task: Task<Void, Never>?\n"
        "  @State private var kind: Kind = .b\n"
        "  @State var set: Set<Int> = [3]\n"
        "  @State var dict: [String: [Int]] = [:]\n"
        "  @State private var color: Color = .red\n"
        "  @State private var size: CGSize = .zero\n"
        "  @State var five: Int? = 5\n"
        "  @State private var six: Int? = 6\n"
        "  @State private var pair: (Int, String?) = (1, nil)\n"
        "  /// documented\n"
        "  @State\n"
        "  private var late: String = \"late\"\n"
        "  var body: some View { Text(late) }\n"
        "  func show() { print(task as Any, kind, set, dict, color, size, five as Any, six as Any, pair, late) }\n"
        "}\n"
        "MainActor.assumeIsolated { V().show(); V(set: [], five: nil).show() }\n",
      .mode = 56, .opt = true },
    { .name = "state: set through a binding of a view", .src =
        "import SwiftUI\n"
        "\n"
        "struct V: View {\n"
        "  @State private var n = 0\n"
        "  @State var m = 10\n"
        "  var body: some View {\n"
        "    let b = $n, c = $m\n"
        "    print(\"body\", n, m)\n"
        "    return Text(\"x\").task { if n == 0 { b.wrappedValue += 1; c.wrappedValue = 11; print(\"set\") } }\n"
        "  }\n"
        "}\n"
        "MainActor.assumeIsolated {\n"
        "  let h = NSHostingView(rootView: V())\n"
        "  let w = NSWindow(contentRect: .init(x: 0, y: 0, width: 50, height: 50), styleMask: [], backing: .buffered, defer: false)\n"
        "  w.contentView = h; h.layoutSubtreeIfNeeded()\n"
        "  for _ in 0..<20 { RunLoop.main.run(until: Date().addingTimeInterval(0.02)); h.layoutSubtreeIfNeeded() }\n"
        "}\n" },
    { .name = "facts: a macro by its implementation", .src =
        "import SwiftUI\n"
        "\n"
        "let ds_macro_facts = 1\n"
        "struct V { @State var x = 1; @State private var y = 2; func show() { print(x, y) } }\n"
        "V().show()\n",
      .hasnt = { "@State" } },
    { .name = "facts: no macro of that name", .src =
        "let ds_macro_facts = 1\n"
        "struct V { @Query var x = 1 }\n",
      .refuse = "'@Query' may be a macro", .skip_original = true },
    { .name = "facts: an implementation that is not known", .src =
        "let ds_macro_facts = 1\n"
        "let x = #Predicate { (n: Int) in n == 1 }\n",
      .refuse = "implemented by 'Other.Thing' is not known", .skip_original = true },
    { .name = "facts: several macros that are not the same", .src =
        "let ds_macro_facts = 1\n"
        "let x = #either { (n: Int) in n == 1 }\n",
      .refuse = "which one of several macros is meant depends on types", .skip_original = true },
    { .name = "facts: the answer is not known", .src =
        "let ds_macro_facts = 1\n"
        "let x = #unclear(1)\n",
      .refuse = "nobody can tell", .skip_original = true },
    { .name = "state refused: type not known", .src =
        "import SwiftUI\n"
        "\n"
        "struct V { @State var x = \"abc\".unicodeScalars.count }\n"
        "print(V().x)\n",
      .refuse = "type of its initial value" },
    { .name = "observable: types of initial values", .src =
        "import Observation\n"
        "\n"
        "struct Point { var x = 0 }\n"
        "@Observable final class A { var a = 1; var p = Point(x: 3); var l = [1, 2]; private(set) var s = \"s\"; init() { p = Point(x: 4) } }\n"
        "let v = A(); v.a += 1; v.p.x += 1; v.l.append(3); print(v.a, v.p.x, v.l, v.s)\n" },
    { .name = "observable refused: initial value of an unknown type", .src =
        "import Observation\n"
        "\n"
        "func made() -> Int { 4 }\n"
        "@Observable final class A { var a = made(); init() {} }\n"
        "print(A().a)\n",
      .refuse = "type of its initial value" },
    { .name = "state refused: open annotation", .src =
        "import SwiftUI\n"
        "\n"
        "struct V { @State var x: Set = [1] }\n"
        "print(V().x)\n",
      .refuse = "not a complete type" },
    { .name = "state refused: two names", .src =
        "import SwiftUI\n"
        "struct V { @State var x = 1, y = 2 }\n",
      .refuse = "single name", .skip_original = true },
    { .name = "state refused: observers", .src =
        "import SwiftUI\n"
        "struct V { @State var x = 1 { didSet { print(\"d\") } } }\n"
        "print(V().x)\n",
      .refuse = "observers", .skip_original = true },
    { .name = "state refused: let", .src =
        "import SwiftUI\n"
        "struct V { @State let x = 1 }\n",
      .refuse = "only a 'var'", .skip_original = true },
    { .name = "state refused: generic arguments", .src =
        "import SwiftUI\n"
        "struct V { @State<Int> var x = 1 }\n"
        "print(V().x)\n",
      .refuse = "generic arguments" },
    { .name = "state refused: another wrapper as well", .src =
        "import SwiftUI\n"
        "@propertyWrapper struct W { var wrappedValue: Int }\n"
        "struct V { @State @W var x = 1 }\n",
      .refuse = "another custom attribute", .skip_original = true },
    { .name = "state refused: import that does not have it", .src =
        "import Foundation\n"
        "struct V { @State var x = 1 }\n",
      .refuse = "'@State' may be a macro", .skip_original = true },
    { .name = "task local: values and scopes", .src =
        "struct Pt: Sendable { var x = 0 }\n"
        "enum T {\n"
        "  @TaskLocal static var a = 1\n"
        "  @TaskLocal static var b: String?\n"
        "  @TaskLocal public static var c: Int = 3\n"
        "  @TaskLocal private static var d: [Int] = [1]\n"
        "  @TaskLocal fileprivate static var e: Int? = nil\n"
        "  @TaskLocal nonisolated static var f: Pt = Pt(x: 2)\n"
        "  @TaskLocal static var g: Int!\n"
        "  static func d2() -> [Int] { $d.withValue([5]) { d } }\n"
        "}\n"
        "print(T.a, T.b as Any, T.c, T.e as Any, T.f.x, T.g as Any, T.d2())\n"
        "T.$a.withValue(5) { print(T.a); T.$a.withValue(6) { T.$b.withValue(\"b\") { print(T.a, T.b as Any) } }; print(T.a) }\n"
        "await T.$a.withValue(9) { await Task { print(\"child\", T.a) }.value; await Task.detached { print(\"detached\", T.a) }.value }\n",
      .mode = 56, .opt = true, .check = dump_4 },
    { .name = "task local: global variables, classes and actors", .src =
        "@TaskLocal var g = 1\n"
        "@TaskLocal private var g2: Int?\n"
        "class C { @TaskLocal static var a = \"c\"; func f() -> String { Self.a } }\n"
        "actor A { @TaskLocal static var n = 2; func f() -> Int { A.n } }\n"
        "@MainActor struct M { @TaskLocal static var m = 1.5 }\n"
        "extension C { @TaskLocal static var ext: Bool = true }\n"
        "print(g, g2 as Any, C().f(), C.ext)\n"
        "$g.withValue(3) { $g2.withValue(4) { print(g, g2 as Any) } }\n"
        "C.$a.withValue(\"d\") { print(C().f()) }\n"
        "print(await A.$n.withValue(8) { await A().f() })\n"
        "await MainActor.run { print(M.m) }\n",
      .check = dump_5 },
    { .name = "task local: the default is made once", .src =
        "func mk() -> Int { print(\"made\"); return 1 }\n"
        "enum T { @TaskLocal static var a: Int = mk() }\n"
        "print(\"start\"); print(T.a); print(T.a); T.$a.withValue(2) { print(T.a) }\n" },
    { .name = "task local refused: no default", .src =
        "struct S { @TaskLocal static var b: Int }\n",
      .refuse = "needs an initial value", .skip_original = true },
    { .name = "task local refused: not static", .src =
        "struct S { @TaskLocal var b = 1 }\n",
      .refuse = "static", .skip_original = true },
    { .name = "task local refused: own type of the name", .src =
        "struct TaskLocal { var a = 1 }\n"
        "enum E { @TaskLocal static var x = 1 }\n",
      .refuse = "declares a type 'TaskLocal'", .skip_original = true },
    { .name = "task local refused: unknown type", .src =
        "enum E { @TaskLocal static var x = \"abc\".unicodeScalars.count }\n"
        "print(E.x)\n",
      .refuse = "type of its initial value" },
    { .name = "predicate: comparisons and logic", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "let k = 2\n"
        "e(#Predicate<P> { $0.n == 1 }, 0)\n"
        "e(#Predicate<P> { a in a.n != k }, 1)\n"
        "e(#Predicate<P> { a in a.n < 1 || a.n <= 2 && a.n > 0 }, 2)\n"
        "e(#Predicate<P> { a in 1 < a.n && a.s >= \"b\" }, 3)\n"
        "e(#Predicate<P> { a in !(a.b) || !a.c }, 4)\n"
        "e(#Predicate<P> { a in a.b == false }, 5)\n"
        "e(#Predicate<P> { a in (a.b || a.c) && a.b }, 6)\n"
        "e(#Predicate<P> { _ in true }, 7)\n"
        "e(#Predicate<P> { a in false || a.b }, 8)\n"
        "e(#Predicate<P> { a in return a.b == true }, 9)\n"
        "e(#Predicate<P> { a in a.b == (k == 1) }, 10)\n",
      .hasnt = { "#Predicate" }, .mode = 56, .check = dump_6 },
    { .name = "predicate: arithmetic and literals", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "let k = \"A\"\n"
        "e(#Predicate<P> { a in (a.n + 1) * 2 - 3 == -a.n + 2 }, 0)\n"
        "e(#Predicate<P> { a in a.n / 2 == a.n % 2 && a.f / 2.0 > -1 }, 1)\n"
        "e(#Predicate<P> { a in a.n == -1 || a.f == -1.5 }, 2)\n"
        "e(#Predicate<P> { a in a.n == 0x1 && a.f < 1e3 && a.n < 1_000 }, 3)\n"
        "e(#Predicate<P> { a in a.s == \"\\\"q\\\"\" || a.s == #\"a\"# }, 4)\n"
        "e(#Predicate<P> { a in a.s == \"\\(k)bc\" }, 5)\n"
        "e(#Predicate<P> { a in \"\"\"\n"
        "  a\n"
        "  \"\"\" == a.s }, 6)\n"
        "e(#Predicate<P> { a in a.n * 2 + 1 > 3 - a.n }, 7)\n",
      .hasnt = { "#Predicate" }, .check = dump_7 },
    { .name = "predicate: optionals", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "e(#Predicate<P> { a in a.o == nil }, 0)\n"
        "e(#Predicate<P> { a in nil != a.o }, 1)\n"
        "e(#Predicate<P> { a in (a.o ?\? 3) > 2 }, 2)\n"
        "e(#Predicate<P> { a in a.oq?.x == 1 }, 3)\n"
        "e(#Predicate<P> { a in a.oq?.r?.z == 1 }, 4)\n"
        "e(#Predicate<P> { a in a.oq!.x == 1 }, 5)\n"
        "e(#Predicate<P> { a in a.oq?.on?.contains(\"x\") == true }, 6)\n"
        "e(#Predicate<P> { a in a.os?.contains(\"x\") ?\? false }, 7)\n"
        "e(#Predicate<P> { a in a.oq?.arr.contains(1) == true }, 8)\n"
        "e(#Predicate<P> { a in a.oq.flatMap { $0.on } == \"xy\" }, 9)\n"
        "e(#Predicate<P> { a in a.o.flatMap { $0 == 1 } ?\? false }, 10)\n"
        "e(#Predicate<P> { a in (a.o ?\? 0) == 0 || a.o! == 1 }, 11)\n",
      .hasnt = { "#Predicate" }, .check = dump_8 },
    { .name = "predicate: collections and strings", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "let k = 2; let xs = [2, 5]\n"
        "e(#Predicate<P> { a in a.arr.contains(1) && !a.arr.contains(where: { $0 == 3 }) }, 0)\n"
        "e(#Predicate<P> { a in a.arr.contains { x in x == a.n } }, 1)\n"
        "e(#Predicate<P> { a in a.arr.contains(where: { (x: Int) in x == a.n }) }, 2)\n"
        "e(#Predicate<P> { a in a.arr.allSatisfy { x in x > a.n } }, 3)\n"
        "e(#Predicate<P> { a in a.arr.filter { $0 > 1 }.count == 1 }, 4)\n"
        "e(#Predicate<P> { a in a.arr.filter({ $0 > 1 }).isEmpty }, 5)\n"
        "e(#Predicate<P> { a in a.s.starts(with: \"A\") || a.arr.isEmpty }, 6)\n"
        "e(#Predicate<P> { a in a.arr[0] == 1 || a.d[\"x\"] == 2 }, 7)\n"
        "e(#Predicate<P> { a in a.d[\"y\", default: 3] == 3 }, 8)\n"
        "e(#Predicate<P> { a in (a.arr.max() ?\? 0) > 1 && a.arr.min() == 1 }, 9)\n"
        "e(#Predicate<P> { a in (1...3).contains(a.n) && (1..<k).contains(a.n) }, 10)\n"
        "e(#Predicate<P> { a in (\"a\"...\"c\").contains(a.s) }, 11)\n"
        "e(#Predicate<P> { a in [1, 3].contains(a.n) }, 12)\n"
        "e(#Predicate<P> { a in [k, 1].contains(a.n) }, 13)\n"
        "e(#Predicate<P> { a in xs.contains(a.n) && !xs.isEmpty }, 14)\n"
        "e(#Predicate<P> { a in a.s.localizedStandardContains(\"B\") }, 15)\n"
        "e(#Predicate<P> { a in a.qs.contains { $0.name == a.s || $0.x == k } }, 16)\n"
        "e(#Predicate<P> { a in a.arr.first == 1 }, 17)\n"
        "e(#Predicate<P> { a in a.s.count == 1 }, 18)\n"
        "e(#Predicate<P> { a in a.t.0 == 1 }, 19)\n",
      .hasnt = { "#Predicate" }, .check = dump_9 },
    { .name = "predicate: conditions and casts", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "let k: Int? = 2\n"
        "e(#Predicate<P> { a in a.b ? a.n == 1 : a.n == 2 }, 0)\n"
        "e(#Predicate<P> { a in if a.b { a.n == 1 } else if a.n == 3 { true } else { false } }, 1)\n"
        "e(#Predicate<P> { a in if let o = a.o { o == 1 } else { false } }, 2)\n"
        "e(#Predicate<P> { a in if let k { a.n == k } else { true } }, 3)\n"
        "e(#Predicate<P> { a in if let o = a.o, let x = a.os { x == \"x\" && o == 1 } else { false } }, 4)\n"
        "e(#Predicate<P> { a in if a.b, a.c { true } else { false } }, 5)\n"
        "e(#Predicate<P> { a in if a.b { return true } else { return false } }, 6)\n"
        "e(#Predicate<P> { a in a.b ? true : a.c }, 7)\n"
        "e(#Predicate<P> { a in (a.n as? Int) == 1 }, 8)\n"
        "e(#Predicate<P> { a in a.n is Int }, 9)\n"
        "e(#Predicate<P> { a in a.s as String == \"a\" }, 10)\n",
      .hasnt = { "#Predicate" }, .check = dump_10 },
    { .name = "predicate: self, captures, generics and types", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "\n"
        "struct S { var k = 1; func f() -> Predicate<P> { #Predicate<P> { $0.n == k } } }\n"
        "final class C: Sendable { let k = 2; func g() -> Predicate<P> { let k = k; return #Predicate<P> { a in a.n == k } } }\n"
        "struct G<T: Equatable & Codable & Sendable> { struct M { var t: T }; let v: T; func f() -> Predicate<M> { let v = v; return #Predicate<M> { $0.t == v } } }\n"
        "let typed: Predicate<P> = #Predicate { $0.n == 2 }\n"
        "let param = #Predicate { (a: P) in a.n != 1 }\n"
        "let ret = #Predicate { (a: P) -> Bool in a.b }\n"
        "let two = #Predicate<P, Q> { a, b in a.n == b.x }\n"
        "let three = #Predicate<P, Q> { $0.n == $1.x }\n"
        "for (i, p) in [S().f(), C().g(), typed, param, ret].enumerated() { e(p, i) }\n"
        "print(try! two.evaluate(P(), Q()), try! three.evaluate(P(), Q(x: 2)))\n"
        "print(try! G(v: \"x\").f().evaluate(.init(t: \"x\")))\n"
        "print(try! [P(), P(n: 2)].filter(#Predicate { $0.n == 2 }).count)\n",
      .hasnt = { "#Predicate" } },
    { .name = "predicate: as arguments, defaults and in closures", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "\n"
        "struct Box { var p: Predicate<P> = #Predicate { $0.n == 1 }; func with(_ q: Predicate<P> = #Predicate<P> { $0.b }) -> Int { ps.filter { x in try! q.evaluate(x) && p.evaluate(x) }.count } }\n"
        "let make: (Int) -> Predicate<P> = { k in #Predicate<P> { a in a.n == k } }\n"
        "print(Box().with(), Box(p: #Predicate { a in a.n > 0 }).with(#Predicate { _ in true }))\n"
        "for i in 1...2 { print(try! ps.map(make(i).evaluate)) }\n"
        "let list = [#Predicate<P> { $0.b }, #Predicate<P> { $0.c }]\n"
        "print(try! list.map { try $0.evaluate(ps[1]) })\n" },
    { .name = "expression: values", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "\n"
        "let k = 4\n"
        "let a = #Expression<P, Int> { $0.n + 1 }\n"
        "let b = #Expression<P, Int> { a in a.arr.count }\n"
        "let c = #Expression { (a: P) in a.n * k }\n"
        "let d = #Expression<P, Int> { a in if a.b { 1 } else { 2 } }\n"
        "for x in ps { print(try! a.evaluate(x), try! b.evaluate(x), try! c.evaluate(x), try! d.evaluate(x)) }\n",
      .hasnt = { "#Expression" }, .check = dump_11 },
    { .name = "predicate refused: a function call", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in f(a.n) }\n",
      .refuse = "this call", .skip_original = true },
    { .name = "predicate refused: an operator", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in a.n & 1 == 1 }\n",
      .refuse = "operator", .skip_original = true },
    { .name = "predicate refused: an implicit member", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in a.s.localizedCompare(\"a\") == .orderedSame }\n",
      .refuse = "not supported", .skip_original = true },
    { .name = "predicate refused: two statements", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in let x = a.b; return x }\n",
      .refuse = "single expression", .skip_original = true },
    { .name = "predicate refused: a chain and an index", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in a.oq?.arr[0] == 1 }\n",
      .refuse = "after '?'", .skip_original = true },
    { .name = "predicate refused: a literal in parentheses", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in a.n == (1) }\n",
      .refuse = "in parentheses", .skip_original = true },
    { .name = "predicate refused: mixed conditions", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in if let o = a.o, o == 1 { true } else { false } }\n",
      .refuse = "mixed", .skip_original = true },
    { .name = "predicate refused: an if without else", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in if a.b { true } }\n",
      .refuse = "without 'else'", .skip_original = true },
    { .name = "predicate refused: a closure argument", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate ({ $0.b })\n",
      .refuse = "trailing closure", .skip_original = true },
    { .name = "predicate refused: a capture list", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { [k] a in a.n == k }\n",
      .refuse = "capture list", .skip_original = true },
    { .name = "predicate refused: $0 behind ?", .src =
        "import Foundation\n"
        "func f(_ x: Int) -> Bool { true }\n"
        "struct Q { var on: String?; var name = \"\"; var arr = [1] }\n"
        "struct P { var n = 1; var b = true; var s = \"\"; var o: Int?; var oq: Q?; var qs: [Q] = [] }\n"
        "let k = 1\n"
        "let p: Predicate<P> = #Predicate { a in a.qs.contains { $0.on?.contains($0.name) == true } }\n",
      .refuse = "'$0' behind", .skip_original = true },
    { .name = "predicate refused: no import", .src =
        "struct P { var n = 1 }\n"
        "let p = #Predicate { (a: P) in a.n == 1 }\n",
      .refuse = "'#Predicate' is not a macro that is known", .skip_original = true },
    { .name = "predicate refused: own macro", .src =
        "import Foundation\n"
        "@freestanding(expression) macro Predicate<T>(_ f: (T) -> Bool) -> Int = #externalMacro(module: \"Nope\", type: \"Nope\")\n"
        "let p = #Predicate { (n: Int) in n == 1 }\n",
      .refuse = "program's own macro", .skip_original = true },
    { .name = "bundle", .src =
        "import Foundation\n"
        "let b = #bundle\n"
        "print(b == Bundle.main, #bundle.bundlePath == Bundle.main.bundlePath)\n",
      .has = { "Bundle(_dsoHandle:" }, .hasnt = { "#bundle" } },
    { .name = "model: attributes, relationships and a store", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "\n"
        "enum Kind: String, Codable { case a, b }\n"
        "@Model final class Owner {\n"
        "  @Attribute(.unique) var name: String\n"
        "  var age: Int = 3\n"
        "  var nick: String?\n"
        "  @Transient var temp = 7\n"
        "  @Relationship(deleteRule: .cascade, inverse: \\Pet.owner) var pets: [Pet] = []\n"
        "  @Attribute(originalName: \"k\") private var kind: Kind = Kind.b\n"
        "  var upper: String { name.uppercased() }\n"
        "  static let limit = 5\n"
        "  init(name: String) { self.name = name }\n"
        "  func kindName() -> String { kind.rawValue }\n"
        "}\n"
        "@Model class Pet { var tag: Int; var owner: Owner?; init(tag: Int, owner: Owner?) { self.tag = tag; self.owner = owner } }\n"
        "@MainActor func run() throws {\n"
        "  let c = try ModelContainer(for: Owner.self, Pet.self, configurations: ModelConfiguration(isStoredInMemoryOnly: true))\n"
        "  let x = c.mainContext\n"
        "  let o = Owner(name: \"o\"); x.insert(o); x.insert(Pet(tag: 1, owner: o)); x.insert(Pet(tag: 2, owner: nil)); x.insert(Owner(name: \"p\"))\n"
        "  try x.save()\n"
        "  o.age += 1; o.nick = \"n\"\n"
        "  let all = try x.fetch(FetchDescriptor<Owner>(predicate: #Predicate { $0.age == 4 }, sortBy: [SortDescriptor(\\.name)]))\n"
        "  print(all.map(\\.name), o.pets.map(\\.tag), o.temp, o.kindName(), o.upper, Owner.limit, o.nick as Any)\n"
        "  print(try x.fetch(FetchDescriptor<Pet>(sortBy: [SortDescriptor(\\.tag)])).map { \"\\($0.tag) \\($0.owner?.name ?\? \"-\")\" })\n"
        "  withObservationTracking { _ = o.age } onChange: { print(\"changed\") }\n"
        "  o.age = 9\n"
        "  for m in Owner.schemaMetadata + Pet.schemaMetadata { print(Mirror(reflecting: m).children.first!.value) }\n"
        "  print(Schema([Owner.self]).entities.map { \"\\($0.name) \\($0.attributes.map(\\.name).sorted()) \\($0.relationships.map(\\.name).sorted())\" }.sorted())\n"
        "}\n"
        "try MainActor.assumeIsolated { try run() }\n",
      .hasnt = { "@Model", "@Attribute", "@Relationship", "#Predicate" }, .check = dump_12 },
    { .name = "model: nested, public, unique and index", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "\n"
        "enum V1: VersionedSchema {\n"
        "  static var versionIdentifier: Schema.Version { .init(1, 0, 0) }\n"
        "  static var models: [any PersistentModel.Type] { [Item.self] }\n"
        "  @Model final class Item { var a: Int; init(a: Int) { self.a = a } }\n"
        "}\n"
        "@Model public class C { #Unique<C>([\\.x], [\\.x, \\.y]); #Index<C>([\\.x]); public var x: Int = 0; public var y: Int = 1; public init() {} }\n"
        "@Model final class T: Codable { @Attribute(.transformable(by: \"NSSecureUnarchiveFromData\")) var d: [String]?; var n: Int = 1; init() {}\n"
        "  init(from d: any Decoder) throws {}\n"
        "  func encode(to e: any Encoder) throws {} }\n"
        "@MainActor func run() throws {\n"
        "  let c = try ModelContainer(for: V1.Item.self, C.self, configurations: ModelConfiguration(isStoredInMemoryOnly: true))\n"
        "  c.mainContext.insert(V1.Item(a: 2)); c.mainContext.insert(C())\n"
        "  print(try c.mainContext.fetch(FetchDescriptor<V1.Item>()).map(\\.a), try c.mainContext.fetch(FetchDescriptor<C>()).map(\\.y))\n"
        "  print(C.schemaMetadata.count, T.schemaMetadata.count, T().n)\n"
        "}\n"
        "try MainActor.assumeIsolated { try run() }\n",
      .check = dump_13 },
    { .name = "model: access levels and values of all kinds", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "\n"
        "struct Pt: Codable, Equatable { var x = 1 }\n"
        "@Model final class A {\n"
        "  private(set) var a: Int = 1\n"
        "  fileprivate var b: [String] = [\"q\"]\n"
        "  var c: Pt = Pt()\n"
        "  var d: Date?\n"
        "  var e: Double = 1.5\n"
        "  @Attribute(.externalStorage) var f: Data?\n"
        "  @Relationship var g: [B]?\n"
        "  @Relationship(.unique, deleteRule: .nullify) var h: B?\n"
        "  static var count = 0\n"
        "  lazy var z = 5\n"
        "  init(a: Int, e: Double = 2) { self.a = a; self.e = e; A.count += 1 }\n"
        "  convenience init() { self.init(a: 8) }\n"
        "  func bump() { a += 1; b.append(\"r\"); c.x = 9 }\n"
        "}\n"
        "@Model final class B { var n: Int = 0; init() {} }\n"
        "let x = A(); x.bump(); print(x.a, x.b, x.c, x.d as Any, x.e, x.f as Any, x.g as Any, x.h as Any, A.count)\n"
        "print(A.schemaMetadata.count, x is any PersistentModel, x == A(), x.hashValue == x.hashValue)\n",
      .refuse = "'lazy'", .skip_original = true },
    { .name = "model: values changed in place", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "\n"
        "struct Pt: Codable, Equatable { var x = 1 }\n"
        "@Model final class A {\n"
        "  private(set) var a: Int = 1\n"
        "  fileprivate var b: [String] = [\"q\"]\n"
        "  var c: Pt = Pt()\n"
        "  var d: Date?\n"
        "  var e: Double = 1.5\n"
        "  @Attribute(.externalStorage) var f: Data?\n"
        "  @Relationship var g: [B]?\n"
        "  nonisolated(unsafe) static var count = 0\n"
        "  init(a: Int, e: Double = 2) { self.a = a; self.e = e; A.count += 1 }\n"
        "  convenience init() { self.init(a: 8) }\n"
        "  func bump() { a += 1; b.append(\"r\"); c.x = 9 }\n"
        "}\n"
        "@Model final class B { var n: Int = 0; init() {} }\n"
        "@MainActor func run() throws {\n"
        "  let k = try ModelContainer(for: A.self, B.self, configurations: ModelConfiguration(isStoredInMemoryOnly: true))\n"
        "  let x = A(); k.mainContext.insert(x); x.bump()\n"
        "  print(x.a, x.b, x.c, x.d as Any, x.e, x.f as Any, x.g as Any, A.count)\n"
        "  print(A.schemaMetadata.count, x == A(), x.persistentModelID == x.persistentModelID)\n"
        "}\n"
        "try MainActor.assumeIsolated { try run() }\n",
      .hasnt = { "@Model" }, .mode = 56 },
    { .name = "state: generic extension, inout and order of side effects", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "struct V<T> { var t: T; @State var a: Int = mk(\"a\"); @State private var b: Int = mk(\"b\"); var c = mk(\"c\") }\n"
        "extension V where T == Int { func f() { bump(&a); a += mk(\"rhs\"); b -= 1; print(t, a, b, c) } }\n"
        "func bump(_ x: inout Int) { x += 1; print(\"in\", x) }\n"
        "V(t: 1).f()\n"
        "V(t: 1, a: mk(\"arg\", 9), c: mk(\"arg c\", 8)).f()\n",
      .mode = 56, .opt = true },
    { .name = "state: a class with its own initializers", .src =
        "import SwiftUI\n"
        "func mk(_ s: String, _ v: Int = 3) -> Int { print(\"make\", s); return v }\n"
        "\n"
        "class K { @State var a: Int = mk(\"a\"); @State private var b: String?; let k: Int\n"
        "  init(k: Int) { self.k = k; print(\"body\") }\n"
        "  init(a: Int) { k = 0; self.a = a; _b = State(initialValue: \"z\") }\n"
        "  func show() { print(a, b as Any, k) } }\n"
        "final class L: K { override init(k: Int) { super.init(k: k + 1) } }\n"
        "K(k: 1).show(); K(a: 6).show(); L(k: 1).show()\n" },
    { .name = "predicate: precedence and nesting", .src =
        "import Foundation\n"
        "struct Q { var x = 1; var name = \"n\"; var arr = [1]; var on: String?; var r: R? }\n"
        "struct R { var z = 1 }\n"
        "struct P { var n = 1; var s = \"a\"; var o: Int?; var b = true; var c = false; var arr = [1, 2]; var q = Q(); var oq: Q?; var t = (1, 2); var d: [String: Int] = [\"x\": 2]; var f = 1.5; var os: String?; var date = Date(timeIntervalSince1970: 5); var qs = [Q()] }\n"
        "let ps = [P(), P(n: 2, s: \"Abc\", o: 1, b: false, c: true, arr: [], oq: Q(on: \"xy\", r: R()), d: [:], f: -1, os: \"x\")]\n"
        "func e(_ p: Predicate<P>, _ line: Int) { print(p); for x in ps { do { print(line, try p.evaluate(x)) } catch { print(line, \"error\") } } }\n"
        "let k = 2\n"
        "\n"
        "e(#Predicate<P> { a in !(a.n == 1 && a.b) || a.arr.contains { x in a.arr.contains { y in x + 1 == y && y == k } } }, 1)\n"
        "e(#Predicate<P> { a in a.n - 1 - 1 == -1 && a.n * (a.n + 1) == 2 }, 2)\n"
        "e(#Predicate<P> { a in (a.o ?\? a.oq?.x ?\? 5) == 5 }, 3)\n"
        "e(#Predicate<P> { a in a.b ? (a.c ? false : true) : a.n >= k }, 4)\n",
      .mode = 56 },
    { .name = "model actor", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "\n"
        "@Model final class I { var a: Int; init(a: Int) { self.a = a } }\n"
        "@ModelActor actor Store { var n = 0; func add(_ a: Int) throws -> Int { modelContext.insert(I(a: a)); try modelContext.save(); n += 1; return try modelContext.fetchCount(FetchDescriptor<I>()) } }\n"
        "let c = try ModelContainer(for: I.self, configurations: ModelConfiguration(isStoredInMemoryOnly: true))\n"
        "let s = Store(modelContainer: c)\n"
        "print(try await s.add(1), try await s.add(2), await s.n)\n",
      .hasnt = { "@ModelActor" }, .check = dump_14 },
    { .name = "query", .src =
        "import SwiftUI\n"
        "import SwiftData\n"
        "\n"
        "@Model class B { var x: Int = 0; init() {} }\n"
        "struct V: View {\n"
        "  @Query var a: [B]\n"
        "  @Query private var b: [B]\n"
        "  @Query(sort: \\B.x) var c: [B]\n"
        "  @Query(filter: #Predicate<B> { $0.x == 1 }, sort: [SortDescriptor(\\B.x)]) private var d: [B]\n"
        "  @Query(sort: \\B.x, order: .reverse, animation: .default) var e: [B]\n"
        "  @Query(FetchDescriptor<B>()) var f: [B]\n"
        "  init() { _a = Query(sort: \\B.x) }\n"
        "  var body: some View { Text(\"\") }\n"
        "}\n"
        "MainActor.assumeIsolated { print(Mirror(reflecting: V()).children.map { \"\\($0.label ?\? \"\") \\(type(of: $0.value))\" }) }\n",
      .hasnt = { "@Query", "#Predicate" }, .check = dump_15 },
    { .name = "model refused: subclass of a model", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "@Model class A { var a: Int = 0; init() {} }\n"
        "@available(macOS 26, *) @Model final class B: A { var b: Int = 0; override init() { super.init() } }\n",
      .refuse = "inherit from another model", .skip_original = true },
    { .name = "model refused: local class", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "func f() { @Model final class A { var a: Int = 0; init() {} } }\n",
      .refuse = "local class", .skip_original = true },
    { .name = "model refused: observers", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "@Model final class A { var a: Int = 0 { didSet { print(\"x\") } }; init() {} }\n"
        "print(1)\n",
      .refuse = "observers", .skip_original = true },
    { .name = "model refused: own access method", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "@Model final class A { var a: Int = 0; init() {}; func access() {} }\n"
        "print(1)\n",
      .refuse = "own member 'access'", .skip_original = true },
    { .name = "query refused: no overlay", .src =
        "import SwiftData\n"
        "struct V { @Query var a: [Int] }\n",
      .refuse = "'@Query' may be a macro", .skip_original = true },
    { .name = "model attribute refused outside of a model", .src =
        "import Foundation\n"
        "import SwiftData\n"
        "struct S { @Attribute(.unique) var a = 1 }\n",
      .refuse = "outside of a model", .skip_original = true },
    { .name = "generable: struct", .src =
        "import FoundationModels\n"
        "\n"
        "@Generable struct A: Equatable { var a: Int; @Guide(description: \"bb\") var b: String; @Guide(description: \"c\", .count(3)) var c: [String]; @Guide(.range(1...3)) let d: Int; var e: Double? ; var f: Int { a }; static let g = 1; var h: Int = 4; var i = 5; let j: Int = 6 }\n"
        "@Generable(description: \"dd\") public struct B { var x: A; private var y: Int?; public init(_ y: Int?) { self.y = y; x = try! A(GeneratedContent(json: json)) } }\n"
        "@Generable(description: \"n\", representNilExplicitlyInGeneratedContent: true) struct N { var a: Int? }\n"
        "let json = #\"{\"a\": 1, \"b\": \"x\", \"c\": [\"y\"], \"d\": 2, \"h\": 7}\"#\n"
        "let a = try A(GeneratedContent(json: json))\n"
        "print(a)\n"
        "print(a.generatedContent.jsonString)\n"
        "print(B(nil).generatedContent.jsonString, B(1).generatedContent.jsonString)\n"
        "print(try N(GeneratedContent(json: \"{}\")).generatedContent.jsonString)\n"
        "let part = try A.PartiallyGenerated(GeneratedContent(json: #\"{\"a\": 1, \"b\": \"x\"}\"#))\n"
        "print(part.a as Any, part.b as Any, part.c as Any)\n"
        "print(A.generationSchema.debugDescription)\n"
        "print(B.generationSchema.debugDescription)\n",
      .hasnt = { "@Generable", "@Guide" }, .check = dump_16 },
    { .name = "added extensions are as available as the type", .src =
        "import FoundationModels\n"
        "import SwiftData\n"
        "@available(macOS 26, *) @Generable struct A { var a: Int }\n"
        "@available(macOS 26, *) enum O { @Generable enum E { case x, y } }\n"
        "@available(macOS 26, *) extension O { @Generable struct In { var b: Int } }\n"
        "@available(macOS 15, *) @Model final class M { var a: Int = 1; init() {} }\n"
        "@available(macOS 15, *) @ModelActor actor W { func f() -> Int { 3 } }\n"
        "if #available(macOS 26, *) {\n"
        "  print(A(a: 1).generatedContent.jsonString, O.E.x.generatedContent.jsonString, O.In(b: 2).generatedContent.jsonString)\n"
        "  print(M().a, W.self)\n"
        "}\n",
      .hasnt = { "@Generable", "@Model" }, .flags = { "-target", "arm64-apple-macos14.0" } },
    { .name = "generable refused: availability on the type and around it", .src =
        "import FoundationModels\n"
        "@available(macOS 26, *) struct O { @available(macOS 26.1, *) @Generable struct A { var a: Int } }\n",
      .refuse = "both on the type and around it", .skip_original = true },
    { .name = "generable: enums", .src =
        "import FoundationModels\n"
        "\n"
        "struct Outer { @Generable enum C { case x, y; case z; func f() -> Int { 1 } } }\n"
        "@Generable(description: \"raw\") enum R: String { case x = \"xx\", y }\n"
        "extension Outer { @Generable enum D: CaseIterable { case q } }\n"
        "for s in [#\"\"x\"\"#, #\"\"z\"\"#, #\"\"no\"\"#] { do { print(try Outer.C(GeneratedContent(json: s))) } catch { print(\"error\", \"\\(error)\".contains(\"Unexpected value \\\\\\\"no\\\\\\\" for C\") || \"\\(error)\".contains(\"Unexpected value\")) } }\n"
        "for s in [#\"\"xx\"\"#, #\"\"y\"\"#, #\"\"x\"\"#] { do { print(try R(GeneratedContent(json: s))) } catch { print(\"error\", \"\\(error)\".contains(\"rawValue\")) } }\n"
        "print(Outer.C.y.generatedContent.jsonString, R.x.generatedContent.jsonString, Outer.D.allCases)\n"
        "print(Outer.C.generationSchema.debugDescription, R.generationSchema.debugDescription)\n",
      .hasnt = { "@Generable" }, .check = dump_17 },
    { .name = "generable refused: conformances that are not known", .src =
        "import FoundationModels\n"
        "protocol Same: Equatable {}\n"
        "@Generable struct B: Same { var a: Int }\n",
      .refuse = "conformance that is not known", .skip_original = true },
    { .name = "generable: copied conformances and an own id", .src =
        "import FoundationModels\n"
        "\n"
        "protocol Same { }\n"
        "@Generable struct A: Codable, Hashable, Sendable, Equatable { var a: Int }\n"
        "@Generable struct B: Same { var a: Int }\n"
        "@Generable struct C { let id: String; var n: Int }\n"
        "func passes<T>(_ t: T.Type) -> [Bool] { [t is any Equatable.Type, t is any Hashable.Type, t is any Identifiable.Type, t is any Encodable.Type] }\n"
        "print(passes(A.PartiallyGenerated.self), passes(B.PartiallyGenerated.self), passes(C.PartiallyGenerated.self))\n"
        "let x = try A.PartiallyGenerated(GeneratedContent(json: #\"{\"a\": 1}\"#)), y = try C.PartiallyGenerated(GeneratedContent(json: #\"{\"id\": \"q\"}\"#))\n"
        "print(x == x, x.a as Any, y.id as Any, y.n as Any, try C(GeneratedContent(json: #\"{\"id\": \"q\", \"n\": 2}\"#)))\n",
      .hasnt = { "@Generable" }, .check = dump_18 },
    { .name = "generable refused: an id that is not generated", .src =
        "import FoundationModels\n"
        "@Generable struct A { let id = 5; var a: Int }\n",
      .refuse = "stored property 'id'", .skip_original = true },
    { .name = "generable: a type in an extension of a nested type", .src =
        "import FoundationModels\n"
        "\n"
        "struct A { struct B {} }; extension A.B { @Generable struct C { var n: Int }; @Generable enum `default` { case a } }\n"
        "print(try A.B.C(GeneratedContent(json: #\"{\"n\": 4}\"#)).n, A.B.`default`.a.generatedContent.jsonString)\n",
      .hasnt = { "@Generable" } },
    { .name = "generable refused: in an extension of a type without a name", .src =
        "import FoundationModels\n"
        "extension [Int] { @Generable struct C { var n: Int } }\n",
      .refuse = "local", .skip_original = true },
    { .name = "generable refused: associated values", .src =
        "import FoundationModels\n"
        "@Generable enum D { case x(Int), y(a: Int) }\n"
        "print(1)\n",
      .refuse = "associated values" },
    { .name = "generable refused: a class", .src =
        "import FoundationModels\n"
        "@Generable final class D { var a = 1 }\n",
      .refuse = "struct or enum", .skip_original = true },
    { .name = "generable refused: guide by key", .src =
        "import FoundationModels\n"
        "@Generable struct D { @Guide(key: \"k\") var a: Int }\n"
        "print(1)\n",
      .refuse = "'@Guide' with an argument", .skip_original = true },
    { .name = "entry: changes in place", .src =
        "import SwiftUI\n"
        "\n"
        "struct Box { var a = [1]; init() { print(\"box\") } }\n"
        "extension EnvironmentValues { @Entry var box = Box(); @Entry var n: Int = 1; @Entry var o: String?; @Entry fileprivate var p: [Int] = [] }\n"
        "extension Transaction { @Entry var t: Bool = false }\n"
        "var e = EnvironmentValues()\n"
        "e.box.a.append(2); e.n += 1; e.o = \"x\"; e.p.append(contentsOf: [1, 2])\n"
        "print(e.box.a, e.n, e.o as Any, e.p, EnvironmentValues().n, Transaction().t)\n"
        "func inc(_ x: inout Int) { x += 5 }\n"
        "inc(&e.n); print(e.n, e[keyPath: \\.n])\n",
      .has = { "_modify", "yield" }, .hasnt = { "@Entry" } },
    { .name = "observable: tracking, order of members and subclasses", .src =
        "import Observation\n"
        "@Observable class A { var a = 1; var b: String = \"b\"; @ObservationIgnored var c = 2; let d = 4; private(set) var e: [Int] = []; var f: Int { a * 2 }\n"
        "  init() {}\n"
        "  init(a: Int) { self.a = a; e = [a] }\n"
        "  func add() { e.append(1); a += 1 } }\n"
        "@Observable final class S: A { var s = 1; override init() { super.init() } }\n"
        "let x = A(a: 5)\n"
        "print(Mirror(reflecting: x).children.map { $0.label ?\? \"\" })\n"
        "withObservationTracking { print(x.f, x.e) } onChange: { print(\"changed\") }\n"
        "x.c = 3; x.b = \"z\"; print(\"not yet\"); x.add(); print(x.a, x.e, x.b)\n"
        "let s = S(); withObservationTracking { _ = s.s } onChange: { print(\"s changed\") }\n"
        "s.a = 2; s.s = 5; print(s.a, s.s, x is any Observable)\n" },
    { .name = "observable and state together", .src =
        "import SwiftUI\n"
        "\n"
        "@Observable final class M { var n = 1; init() {} }\n"
        "struct V { @State private var m = M(); @State var k = 0; func show() { m.n += 1; print(m.n, k) } }\n"
        "V().show()\n" },
    { .name = "preview, option set and conditions", .src =
        "import SwiftUI\n"
        "\n"
        "struct O: OptionSet { let rawValue: Int; static let a = O(rawValue: 1) }\n"
        "struct V: View { #if os(macOS)\n"
        "  @State var x = 1\n"
        "#else\n"
        "  @State var x = \"no\"\n"
        "#endif\n"
        "  var body: some View { Text(\"a\") } }\n"
        "#Preview { V() }\n"
        "#Preview(\"n\") { @Previewable @State var q = 1; Text(\"\\(q)\") }\n"
        "print(V().x, O.a.rawValue)\n" },
    { .name = "refused: animatable", .src =
        "import SwiftUI\n"
        "@Animatable struct S: Shape { var a: Double; func path(in r: CGRect) -> Path { Path() } }\n"
        "print(1)\n",
      .refuse = "'@Animatable' depends", .skip_original = true },
    { .name = "refused: debug description", .src =
        "@DebugDescription struct S: CustomDebugStringConvertible { var a = 1; var debugDescription: String { \"S \\(a)\" } }\n"
        "print(S())\n",
      .refuse = "'@DebugDescription'", .skip_original = true },
    { .name = "refused without source: test", .src =
        "import Testing\n"
        "@Test func f() {}\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused without source: expect", .src =
        "import Testing\n"
        "func f() { #expect(1 == 1) }\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused without source: require", .src =
        "import Testing\n"
        "func f() throws { try #require(Bool(true)) }\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused without source: suite", .src =
        "import Testing\n"
        "@Suite struct S { func f() {} }\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused without source: playground", .src =
        "import Playgrounds\n"
        "#Playground { print(1) }\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused without source: tip rule", .src =
        "import TipKit\n"
        "struct T: Tip { var title: Text { Text(\"\") }; var rules: [Rule] { #Rule(Self.did) { $0.donations.count > 1 } } }\n",
      .refuse = "reports its source text", .skip_original = true },
    { .name = "refused: unknown attribute", .src =
        "struct S { @Unheard var a = 1 }\n",
      .refuse = "'@Unheard' may be a macro", .skip_original = true },
    { .name = "refused: unknown attribute on a function", .src =
        "@Unheard func f() {}\n",
      .refuse = "'@Unheard' may be a macro", .skip_original = true },
    { .name = "refused: unknown attribute on a type", .src =
        "@Unheard struct S {}\n",
      .refuse = "'@Unheard' may be a macro", .skip_original = true },
    { .name = "refused: unknown attribute on a parameter", .src =
        "func f(@Unheard a: Int) {}\n",
      .refuse = "not known on a parameter", .skip_original = true },
    { .name = "refused: unknown expression", .src =
        "let x = #unheard(1)\n",
      .refuse = "'#unheard' is not a macro", .skip_original = true },
    { .name = "refused: own attached macro", .src =
        "@attached(member) macro Model() = #externalMacro(module: \"X\", type: \"Y\")\n"
        "@Model class C {}\n",
      .refuse = "program's own macro", .skip_original = true },
    { .name = "nothing to do", .src =
        "import Foundation\n"
        "struct S { @available(*, deprecated) func f() {}; @inline(never) func g() -> String { #function } }\n"
        "@MainActor final class C { @objc dynamic var a = 1; lazy var b = 2 }\n"
        "@propertyWrapper struct W { var wrappedValue: Int }\n"
        "@resultBuilder enum B { static func buildBlock(_ x: Int...) -> Int { x.count } }\n"
        "struct U { @W var a = 1; @B var n: Int { 1; 2 } }\n"
        "if #available(macOS 12, *) { print(S().g(), U().a, U().n) }\n",
      .untouched = true },
};

int main(int argc, char **argv) {
    return ds_run_cases("macro", k_cases, DS_COUNT(k_cases), pass, argc, argv);
}
