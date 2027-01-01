/*
 * test_facts.c: facts about declarations that the stock declaration dump does not show or that programs seldom have:
 * isolation, entry points, local declarations, attributes, added members, the @objcMembers rule. The expected answers are
 * those of the stock compiler 6.4.4 (-emit-silgen: symbols, vtables, `// Isolation:` lines).
 */
#include "prelude.h"

static OneCx *opened(const char *text, bool main_actor, uint32_t mode) {
    OneCx *cx = one_test_cx("M");
    OneOptions *options = (OneOptions *)(uintptr_t)cx->options;
    options->default_main_actor = main_actor;
    options->language_mode = mode;
    options->parse_as_library = true;
    CHECK(add_prelude(cx));
    CHECK(add_text(cx, text));
    CHECK(dcl_infer_all(cx));
    return cx;
}

/* `path` "K.f(_:)": the member f(_:) of K; "f()": a global. */
static const Dcl *at(OneCx *cx, const char *path) {
    const char *paren = strchr(path, '('), *dot = NULL;
    for (const char *p = path; *p && (!paren || p < paren); p++) {
        if (*p == '.') dot = p;
    }
    const char *type = dot ? arena_copy_bytes(cx->arena, path, (size_t)(dot - path)) : "";
    const Dcl *d = dcl_find(cx, "M", type, dot ? dot + 1 : path, NULL);
    if (!d && !paren) d = dcl_find_type(cx, "M", path);
    if (!CHECK(d != NULL)) fprintf(stderr, "    %s\n", path);
    return d;
}

static const char *type_at(OneCx *cx, const char *path) {
    const Dcl *d = at(cx, path);
    const Ty *t = d ? dcl_type(cx, d) : NULL;
    return t ? ty_str(cx, t) : "";
}

static const char *iso_at(OneCx *cx, const char *path) {
    static const char *const names[] = {"none", "caller", "actor", "self", "param", "erased", "unknown"};
    const Dcl *d = at(cx, path);
    if (!d) return "";
    const DclIso iso = dcl_isolation(cx, d);
    return iso.kind == DCL_ISO_GLOBAL_ACTOR ? ty_str(cx, iso.actor) : names[iso.kind];
}

/* ---- Isolation ---- */

static void isolation(void) {
    static const char text[] =
        "@MainActor protocol P { func shown() }\n"
        "class K: P { func shown() {}\n func own() {}\n nonisolated func free() {} }\n"
        "struct S { @MainActor func on() {}\n func off() {}\n nonisolated(nonsending) func with() async {} }\n"
        "extension S: P { func shown() {}\n func extra() {} }\n"
        "actor A { func inside() {}\n static func outside() {}\n nonisolated let n = 1\n init() {} }\n"
        "@globalActor actor G { static let shared = G() }\n"
        "@G func onG() {}\n"
        "func plain() {}\n"
        "func given(_ a: isolated A) {}\n"
        "@MainActor class Base { func f() {} }\n"
        "class Derived: Base { override func f() {}\n func g() {} }\n"
        "@MainActor extension S { func inExt() {} }\n";
    OneCx *cx = opened(text, false, 6);
    const char *main_actor = "_Concurrency.MainActor";
    CHECK_STR(iso_at(cx, "K"), main_actor);
    CHECK_STR(iso_at(cx, "K.shown()"), main_actor);
    CHECK_STR(iso_at(cx, "K.own()"), main_actor);
    CHECK_STR(iso_at(cx, "K.free()"), "none");
    CHECK_STR(iso_at(cx, "S"), "none");
    CHECK_STR(iso_at(cx, "S.on()"), main_actor);
    CHECK_STR(iso_at(cx, "S.off()"), "none");
    CHECK_STR(iso_at(cx, "S.shown()"), main_actor);
    CHECK_STR(iso_at(cx, "S.extra()"), "none");
    CHECK_STR(iso_at(cx, "S.inExt()"), main_actor);
    CHECK_STR(iso_at(cx, "A.inside()"), "self");
    CHECK_STR(iso_at(cx, "A.outside()"), "none");
    CHECK_STR(iso_at(cx, "A.n"), "none");
    CHECK_STR(iso_at(cx, "onG()"), "M.G");
    CHECK_STR(iso_at(cx, "plain()"), "none");
    CHECK_STR(iso_at(cx, "given(_:)"), "param");
    CHECK_STR(iso_at(cx, "Derived.f()"), main_actor);
    CHECK_STR(iso_at(cx, "Derived.g()"), main_actor);
    one_test_cx_free(cx);

    cx = opened("func plain() {}\nnonisolated func free() {}\nstruct S { func f() {}\n var v = 1 }\nactor A { func f() {} }\n"
                "let g: Int = 1\nenum E { case a }\n", true, 6);
    CHECK_STR(iso_at(cx, "plain()"), main_actor);
    CHECK_STR(iso_at(cx, "free()"), "none");
    CHECK_STR(iso_at(cx, "S.f()"), main_actor);
    CHECK_STR(iso_at(cx, "S.v"), main_actor);
    CHECK_STR(iso_at(cx, "A.f()"), "self");
    CHECK_STR(iso_at(cx, "g"), main_actor);
    one_test_cx_free(cx);
}

/* Every line is what `// Isolation:` says in the stock SIL of these programs. */
static const char iso_text[] =
    "struct Other { static func main() {} }\n@main struct App { static func main() {}\n static func other() {} }\n"
    "protocol AP: Actor { func req1()\n var req2: Int { get }\n static func req3() }\nextension AP { func ext1() {}\n static func ext3() {} }\n"
    "nonisolated protocol NonP { func h()\n func h2() }\nextension NonP { func ne() {} }\n"
    "struct PS: NonP { func h() {}\n func h2() {}\n func own() {} }\n"
    "@MainActor struct MS: NonP { func h() {}\n func own() {} }\nextension MS { func h2() {} }\n"
    "nonisolated protocol NB { func f4() }\nnonisolated protocol NQ: NB { func g4() }\n"
    "@MainActor struct G5: NQ { func f4() {}\n func g4() {} }\n"
    "protocol R { nonisolated func r() }\n@MainActor struct RS: R { func r() {} }\n"
    "nonisolated struct NS { func a() {} }\nextension NS { func b() {} }\n"
    "nonisolated class NC {}\nclass NC2: NC {}\nclass WD { deinit {} }\n@MainActor class ME {}\n"
    "nonisolated protocol NSP: Sendable { func a() }\nstruct T: NSP { func a() {}\n func own() {} }\nextension T { func ext() {} }\n";

static void inferred_isolation(void) {
    static const struct { const char *path, *plain, *by_default; } table[] = {
        {"Other.main()", "none", "main"}, {"App.main()", "main", "main"}, {"App.other()", "none", "main"},
        {"AP.req1()", "self", "self"}, {"AP.req2", "self", "self"}, {"AP.req3()", "none", "none"},
        {"AP.ext1()", "self", "self"}, {"AP.ext3()", "none", "none"},
        {"NonP.ne()", "none", "main"}, {"PS.h()", "none", "main"}, {"PS.h2()", "none", "main"}, {"PS.own()", "none", "main"},
        {"MS.h()", "none", "main"}, {"MS.own()", "main", "main"}, {"MS.h2()", "main", "main"},
        {"G5.f4()", "none", "none"}, {"G5.g4()", "none", "main"}, {"RS.r()", "none", "main"},
        {"NS.a()", "none", "none"}, {"NS.b()", "none", "main"}, {"ME.init()", "main", "main"}, {"NC2.init()", "none", "none"},
        {"T.a()", "none", "none"}, {"T.own()", "none", "none"}, {"T.ext()", "none", "none"},
    };
    static const struct { const char *type; bool plain, by_default; } deinits[] = {
        {"NC", false, false}, {"NC2", false, false}, {"WD", false, false}, {"ME", false, true},
    };
    for (int by_default = 0; by_default < 2; by_default++) {
        OneCx *cx = opened(iso_text, by_default, 5);
        for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
            const char *want = by_default ? table[i].by_default : table[i].plain;
            const char *got = iso_at(cx, table[i].path);
            if (!CHECK_STR(got, !strcmp(want, "main") ? "_Concurrency.MainActor" : want)) {
                fprintf(stderr, "    %s, default %d\n", table[i].path, by_default);
            }
        }
        for (size_t i = 0; i < sizeof deinits / sizeof deinits[0]; i++) {
            const Dcl *d = dcl_find(cx, "M", deinits[i].type, "deinit", NULL);
            const bool want = by_default ? deinits[i].by_default : deinits[i].plain;
            if (!CHECK(d && ((d->flags & DCL_F_ISOLATED_DEINIT) != 0) == want)) fprintf(stderr, "    %s\n", deinits[i].type);
        }
        one_test_cx_free(cx);
    }

    static const char values[] = "@MainActor struct SM { var a: Int = 1\n let b: String }\n@MainActor struct SZ { var a = 1 }\n"
                                 "@MainActor class BI { isolated deinit {} }\nclass BI2: BI {}\nactor AE { isolated deinit {} }\n";
    for (uint32_t mode = 5; mode <= 6; mode++) {
        OneCx *cx = opened(values, false, mode);
        CHECK_STR(iso_at(cx, "SM.init(a:b:)"), "none");
        CHECK_STR(iso_at(cx, "SZ.init()"), mode == 5 ? "_Concurrency.MainActor" : "none");
        const Dcl *d = dcl_find(cx, "M", "BI2", "deinit", NULL);
        CHECK(d && (d->flags & DCL_F_ISOLATED_DEINIT) && dcl_isolation(cx, d).kind == DCL_ISO_GLOBAL_ACTOR);
        d = dcl_find(cx, "M", "AE", "deinit", NULL);
        CHECK(d && dcl_isolation(cx, d).kind == DCL_ISO_SELF);
        one_test_cx_free(cx);
    }
}

/* ---- Objective-C ---- */

static const char objc_text[] =
    "import Foundation\n"
    "class Own {}\nstruct St {}\nenum E: Int { case a }\n@objc enum OE: Int { case a }\nprotocol Sp {}\n@objc protocol Op {}\n"
    "@objcMembers class U: NSObject {\n"
    " func n01(_ x: Own) {}\n func n03(_ x: St) {}\n func n04(_ x: E) {}\n func y05(_ x: OE) {}\n func n06(_ x: Sp) {}\n"
    " func y07(_ x: Op) {}\n func n09(_ x: Int?) {}\n func y10(_ x: String?) {}\n func y11(_ x: [Int]) {}\n"
    " func n12(_ x: [St]) {}\n func y13(_ x: [String: Any]) {}\n func y14(_ x: Set<Int>) {}\n func y15(_ x: Any) {}\n"
    " func y16(_ x: AnyObject) {}\n func y17(_ x: () -> Void) {}\n func n18(_ x: (St) -> Void) {}\n"
    " func y19(_ x: @escaping (Int) -> String) {}\n func n20(_ x: Own.Type) {}\n func y21(_ x: UnsafePointer<Int>) {}\n"
    " func n22(_ x: UnsafeMutablePointer<St>) {}\n func y23(_ x: Selector) {}\n func n24(_ x: inout Int) {}\n"
    " func n25(_ x: Int...) {}\n func y30() throws {}\n func n31() throws -> Int { 1 }\n func y32() throws -> String { \"\" }\n"
    " func n33() throws -> String? { \"\" }\n func n34() throws -> Own { Own() }\n func n35() throws -> Bool { true }\n"
    " func y36() async {}\n func y37() async throws -> Int { 1 }\n func n38() async -> St { St() }\n"
    " func y40(_ x: any Error) {}\n func y42(_ x: Float) {}\n func y44() -> Self { self }\n func y45(_ x: Op & Sendable) {}\n"
    " func y49(_ x: (() -> Void)?) {}\n func y52(_ x: Op.Type) {}\n func n53(_ x: [Own]?) {}\n func y54(_ x: [[Int]]) {}\n"
    " func n55(_ x: [Int?]) {}\n func y56(_ x: UInt8, _ y: Int16, _ z: Double, _ b: Bool) {}\n func n57(_ x: some Op) {}\n"
    " func n62(_ x: @Sendable () async -> Void) {}\n func n63(_ x: () throws -> Void) {}\n func y65(_ x: Int = 3) {}\n"
    " fileprivate func n66() {}\n private func n67() {}\n static func y68() {}\n class func y69() {}\n"
    " func y71(_ x: UnsafePointer<Int>?) {}\n func y72(_ x: AnyClass) {}\n func n73(_ x: [Int: St]) {}\n"
    " @nonobjc func n75() {}\n final func y76() {}\n @MainActor func y77() {}\n"
    " var nb1: Own? = nil\n weak var nb3: Own?\n private var nb5: Int = 1\n private(set) var yb6: Int = 1\n"
    " var nb7: Int { get throws { 1 } }\n let yb8: String = \"x\"\n var yb9: (Int) -> Void = { _ in }\n"
    " static let yc1: Int = 1\n class nIn {}\n}\n"
    "extension U { func y80() {}\n func n81(_ x: St) {}\n var y82: Int { 1 } }\n"
    "class V: U { func y83() {}\n func n84(_ s: St) {} }\n"
    "extension V { func y85() {} }\n";

static void objc_members(void) {
    OneCx *cx = opened(objc_text, false, 6);
    static const char *const types[] = {"U", "V"};
    uint32_t seen = 0;
    for (size_t i = 0; i < 2; i++) {
        const Dcl *type = dcl_find_type(cx, "M", types[i]);
        DclList members, extensions;
        if (!CHECK(type && dcl_members(cx, type, &members) && dcl_extensions(cx, type, &extensions))) {
            fprintf(stderr, "    %s: %s\n", types[i], type ? dcl_why(cx, type) : "not found");
            continue;
        }
        for (uint32_t k = 0; k <= extensions.count; k++) {
            if (k && !CHECK(dcl_members(cx, extensions.items[k - 1], &members))) break;
            for (uint32_t m = 0; m < members.count; m++) {
                const Dcl *d = members.items[m];
                if (!d->name.len || (d->name.ptr[0] != 'y' && d->name.ptr[0] != 'n') || dcl_is_type(d)) continue;
                seen++;
                if (!CHECK(((d->flags & DCL_F_OBJC) != 0) == (d->name.ptr[0] == 'y'))) fprintf(stderr, "    %s\n", dcl_full_name(cx, d));
            }
        }
    }
    CHECK(seen == 70);
    CHECK(at(cx, "U.y80()")->flags & DCL_F_DYNAMIC);
    CHECK(!(at(cx, "U.y30()")->flags & DCL_F_DYNAMIC));
    one_test_cx_free(cx);

    cx = opened("import Foundation\n@objc protocol P1 { func m1(_ x: Int) -> String\n @objc optional func o() }\n"
                "@objc protocol P2: P1 {}\n"
                "class B: NSObject, P2 { func m1(_ x: Int) -> String { \"\" }\n func other() {} }\n"
                "class C: NSObject { func m1(_ x: Int) -> String { \"\" } }\nextension C: P1 {}\n"
                "class D: B { func o() {}\n override func m1(_ x: Int) -> String { \"\" } }\n"
                "class E: NSObject { override var description: String { \"\" }\n final override var hash: Int { 1 } }\n",
                false, 6);
    CHECK(at(cx, "B.m1(_:)")->flags & DCL_F_OBJC);
    CHECK(!(at(cx, "B.other()")->flags & DCL_F_OBJC));
    CHECK(at(cx, "C.m1(_:)")->flags & DCL_F_OBJC);
    CHECK(at(cx, "D.o()")->flags & DCL_F_OBJC);
    CHECK((at(cx, "D.m1(_:)")->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) == DCL_F_OBJC);
    CHECK((at(cx, "E.description")->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) == (DCL_F_OBJC | DCL_F_DYNAMIC));
    CHECK((at(cx, "E.hash")->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) == DCL_F_OBJC);
    one_test_cx_free(cx);
}

/* ---- Inits that nobody wrote ---- */

static const char *implicit_inits(OneCx *cx, const char *type) {
    OneText text = {.arena = cx->arena};
    DclList members;
    one_text(&text, "%s", "");
    if (!CHECK(dcl_members(cx, dcl_find_type(cx, "M", type), &members))) return "";
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->kind != DCL_INIT || !(d->flags & DCL_F_IMPLICIT)) continue;
        one_text(&text, "%s%s%s;", ty_str(cx, dcl_type(cx, d)), dcl_init_traps(d) ? " traps" : "",
                 d->flags & DCL_F_REQUIRED ? " required" : "");
    }
    return text.items;
}

static void inits(void) {
    OneCx *cx = opened("class A { init(a: Int) {}\n init(d: Int) {}\n init(d: String) {}\n required init(c: Int) {}\n"
                       " convenience init(m: Int) { self.init(a: 1) }\n fileprivate init(f: Int) {}\n private init(p: Int) {} }\n"
                       "class B: A {}\n"
                       "class C: A { override init(d: Int) { super.init(d: d) }\n required init(c: Int) { super.init(c: c) } }\n"
                       "class D: A { override convenience init(a: Int) { self.init(d: a) } }\n"
                       "class E: C { var q: Int = 1 }\n"
                       "struct S { var a: Int\n var b: Int?\n let c: Int = 1\n let d: String }\n"
                       "struct T { var a: Int = 1 }\n", false, 6);
    CHECK_STR(implicit_inits(cx, "B"), "(Swift.Int) -> M.B;(Swift.Int) -> M.B;(Swift.String) -> M.B;(Swift.Int) -> M.B required;"
                                       "(Swift.Int) -> M.B;");
    CHECK_STR(implicit_inits(cx, "C"), "(Swift.Int) -> M.C traps;(Swift.String) -> M.C traps;(Swift.Int) -> M.C traps;");
    CHECK_STR(implicit_inits(cx, "D"), "(Swift.Int) -> M.D;(Swift.String) -> M.D;(Swift.Int) -> M.D required;(Swift.Int) -> M.D;");
    CHECK_STR(implicit_inits(cx, "E"), "(Swift.Int) -> M.E;(Swift.Int) -> M.E required;");
    CHECK_STR(type_at(cx, "S.init(a:b:d:)"), "(Swift.Int, Swift.Optional<Swift.Int>, Swift.String) -> M.S");
    CHECK(at(cx, "T.init()") != NULL);
    const DclParam *params;
    uint32_t count;
    CHECK(dcl_params(cx, at(cx, "T.init(a:)"), &params, &count) && count == 1 && params[0].def == DCL_DEF_GENERATOR && !params[0].expr);
    one_test_cx_free(cx);

    cx = opened("class GB<T, S: Sequence> { init(v: T, _ s: S.Element) {}\n init(w: [T]) throws {}\n init<Q>(q: Q, t: T) {} }\n"
                "class GC<U>: GB<[U], String> {}\nclass GD: GC<Int> {}\n", false, 6);
    CHECK_STR(type_at(cx, "GC.init(v:_:)"), "(Swift.Array<$0_0>, Swift.Character) -> M.GC<$0_0>");
    CHECK_STR(type_at(cx, "GC.init(w:)"), "(Swift.Array<Swift.Array<$0_0>>) throws -> M.GC<$0_0>");
    CHECK_STR(type_at(cx, "GD.init(v:_:)"), "(Swift.Array<Swift.Int>, Swift.Character) -> M.GD");
    one_test_cx_free(cx);
}

/* ---- Storage ---- */

static uint32_t entries(OneCx *cx, const char *path) {
    DclStorage s;
    const Dcl *d = at(cx, path);
    return d && CHECK(dcl_storage(cx, d, &s)) ? s.entry_points : 0;
}
#define ACC(which) (1u << DCL_##which)

static void storage(void) {
    OneCx *cx = opened("struct S { var a: Int = 1\n let b: Int = 1\n var c: Int { 1 }\n var d: Int { get { 1 } set {} }\n"
                       " var e: Int = 1 { willSet {} didSet {} }\n private var f: Int = 1\n subscript(i: Int) -> Int { i }\n"
                       " var g: Int { mutating get { 1 } nonmutating set {} }\n lazy var h: Int = 1\n"
                       " var i: Int { @storageRestrictions(initializes: a, accesses: b) init { } get { 1 } set {} } }\n"
                       "class K { weak var w: K?\n unowned let u: K\n unowned(unsafe) var x: K\n init(k: K) { u = k\n x = k } }\n"
                       "class L: K { override var w: K? { didSet {} } }\n"
                       "protocol P { var a: Int { get }\n var b: Int { get set } }\nlet g: Int = 1\nvar v: Int { 1 }\n", false, 6);
    DclStorage s;
    CHECK(entries(cx, "S.a") == (ACC(GET) | ACC(SET) | ACC(MODIFY)));
    CHECK(entries(cx, "S.b") == ACC(GET));
    CHECK(entries(cx, "S.c") == ACC(GET));
    CHECK(entries(cx, "S.d") == (ACC(GET) | ACC(SET) | ACC(MODIFY)));
    CHECK(entries(cx, "S.f") == (ACC(GET) | ACC(SET)));
    CHECK(entries(cx, "S.subscript(_:)") == ACC(GET));
    CHECK(entries(cx, "P.a") == ACC(GET));
    CHECK(entries(cx, "P.b") == (ACC(GET) | ACC(SET) | ACC(MODIFY)));
    CHECK(entries(cx, "g") == 0);
    CHECK(entries(cx, "v") == ACC(GET));
    CHECK(dcl_storage(cx, at(cx, "S.e"), &s) && s.stored && s.observed && s.settable && s.direct_here == false);
    CHECK(s.written == (ACC(WILL_SET) | ACC(DID_SET)));
    CHECK(dcl_storage(cx, at(cx, "S.g"), &s) && s.get_mutating && s.set_nonmutating && !s.stored);
    CHECK(dcl_storage(cx, at(cx, "S.i"), &s) && s.initializes.count == 1 && s.accesses.count == 1 &&
          s.initializes.items[0] == at(cx, "S.a") && s.accesses.items[0] == at(cx, "S.b"));
    CHECK(dcl_storage(cx, at(cx, "K.w"), &s) && s.is_ref && s.ref == TY_REF_WEAK && s.settable);
    CHECK(dcl_storage(cx, at(cx, "K.u"), &s) && s.is_ref && s.ref == TY_REF_UNOWNED && !s.settable);
    CHECK(dcl_storage(cx, at(cx, "K.x"), &s) && s.is_ref && s.ref == TY_REF_UNMANAGED);
    CHECK(dcl_storage(cx, at(cx, "L.w"), &s) && !s.stored && s.observed && s.settable);
    CHECK_STR(type_at(cx, "K.w"), "Swift.Optional<M.K>");
    const Dcl *get = dcl_accessor(cx, at(cx, "S.subscript(_:)"), DCL_GET);
    CHECK(get && get->acc_ast && get->acc_ast->has_body && get->acc_ast->body_count == 1);
    CHECK(dcl_accessor(cx, at(cx, "S.b"), DCL_SET) == NULL);
    one_test_cx_free(cx);
}

/* The vtable and the symbols of stock: what cannot be copied is read in place. */
static void noncopyable_storage(void) {
    OneCx *cx = opened("struct Mv: ~Copyable {}\nclass KH { var m: Mv = Mv()\n var c: Mv { Mv() }\n final var f: Int = 1 }\n"
                       "protocol PH: ~Copyable { associatedtype A: ~Copyable\n associatedtype C\n var a: A { get }\n var b: Mv { get set }\n"
                       " var c: C { get } }\n", false, 6);
    CHECK(entries(cx, "KH.m") == (ACC(READ) | ACC(SET) | ACC(MODIFY)));
    CHECK(entries(cx, "KH.c") == (ACC(GET) | ACC(READ)));
    CHECK(entries(cx, "PH.a") == ACC(READ));
    CHECK(entries(cx, "PH.b") == (ACC(READ) | ACC(SET) | ACC(MODIFY)));
    CHECK(entries(cx, "PH.c") == ACC(GET));
    one_test_cx_free(cx);
}

/* ---- Types ---- */

static void types(void) {
    OneCx *cx = opened("protocol P { associatedtype X }\nprotocol Q: P where X: Q { associatedtype Y: Q }\n"
                       "typealias F = (inout Int, borrowing K, consuming K) -> Void\nclass K {}\n"
                       "func a(_ f: (inout () -> Void, consuming K) -> Void) {}\n"
                       "func b(_ m: (any P).Type, _ n: any P.Type, _ o: P.Protocol) {}\n"
                       "func c<each T>(_ t: repeat each T) -> (repeat each T) { fatalError() }\n"
                       "func d<T: Q>(_ t: T) -> T.Y.X { fatalError() }\n"
                       "struct G<A> { struct H<B> { typealias Both = (A, B) } }\n"
                       "extension G { struct I { let a: A } }\n"
                       "func e(_ x: G<Int>.H<String>.Both, _ y: G<Bool>.I) {}\n"
                       "extension Int { static let answer = known() }\n"
                       "func f(_ x: some P, _ y: @escaping @MainActor () -> Void) {}\n"
                       "struct R<each T> { init(_ t: repeat each T) {}\n func me() -> R { self } }\nstruct One<T> {}\n"
                       "func g<each T>(_ t: (repeat each T), _ r: R<repeat each T>, _ s: R<(repeat each T)>) {}\n"
                       "func h<each T>(_ o: One<(repeat each T)>, _ r: R<Int, repeat each T>, _ a: [(repeat each T)]) {}\n"
                       "func i<each T>(_ f: (repeat each T) -> Void, _ g: ((repeat each T)) -> Void) {}\n"
                       "func j<each T>(_ o: One<repeat each T>) {}\n", false, 6);
    CHECK_STR(type_at(cx, "a(_:)"), "(@noescape (inout () -> (), consuming M.K) -> ()) -> ()");
    CHECK_STR(type_at(cx, "b(_:_:_:)"), "((any M.P).Type, any M.P.Type, (any M.P).Type) -> ()");
    CHECK_STR(type_at(cx, "c(_:)"), "(repeat each $0_0) -> (repeat each $0_0)");
    CHECK_STR(type_at(cx, "d(_:)"), "($0_0) -> $0_0.[M.Q]Y.[M.P]X");
    CHECK_STR(type_at(cx, "e(_:_:)"), "((Swift.Int, Swift.String), M.G<Swift.Bool>.I) -> ()");
    CHECK_STR(type_at(cx, "R.init(_:)"), "(repeat each $0_0) -> M.R<Pack{repeat each $0_0}>");
    CHECK_STR(type_at(cx, "R.me()"), "() -> M.R<Pack{repeat each $0_0}>");
    CHECK_STR(type_at(cx, "g(_:_:_:)"),
              "((repeat each $0_0), M.R<Pack{repeat each $0_0}>, M.R<Pack{(repeat each $0_0)}>) -> ()");
    CHECK_STR(type_at(cx, "h(_:_:_:)"), "(M.One<(repeat each $0_0)>, M.R<Pack{Swift.Int, repeat each $0_0}>, "
                                        "Swift.Array<(repeat each $0_0)>) -> ()");
    CHECK_STR(type_at(cx, "i(_:_:)"), "(@noescape (repeat each $0_0) -> (), @noescape ((repeat each $0_0)) -> ()) -> ()");
    CHECK(!ty_known(dcl_type(cx, at(cx, "j(_:)"))));
    const Dcl *answer = dcl_find(cx, "M", "Swift.Int", "answer", NULL);
    CHECK(answer && !ty_known(dcl_type(cx, answer)));
    one_test_cx_free(cx);
}

/* ---- Local declarations, private names, added members, attributes ---- */

static void places(void) {
    OneCx *cx = opened("func outer() { func twin() {}\n do { func twin() {} }\n struct Local {} }\n"
                       "func pair() { let (a, b) = (1, 2) }\nprivate func hidden() {}\nstruct S { private var x: Int = 1\n func f() {} }\n"
                       "@propertyWrapper struct W { var wrappedValue: Int }\n@resultBuilder struct B {}\n"
                       "struct T { @W var a: Int = 1\n @B func made() {}\n @available(*, deprecated) func old() {} }\n", false, 6);
    const Dcl *outer = at(cx, "outer()");
    const DclLocals *locals = dcl_locals(cx, outer, dcl_rec(outer)->in);
    if (CHECK(locals && locals->items.count == 3)) {
        const Dcl *first = dcl_add_local(cx, locals->items.items[0].decl, 0, outer);
        const Dcl *second = dcl_add_local(cx, locals->items.items[1].decl, 0, outer);
        CHECK(first && first == dcl_add_local(cx, locals->items.items[0].decl, 0, outer));
        CHECK(dcl_is_local(first) && dcl_local_index(cx, first) == 0 && dcl_local_index(cx, second) == 1);
        CHECK(dcl_context(first) == outer);
    }
    const Dcl *pair = at(cx, "pair()");
    locals = dcl_locals(cx, pair, dcl_rec(pair)->in);
    if (CHECK(locals && locals->items.count == 2)) {
        DclStorage s;
        const Dcl *b = dcl_add_local(cx, locals->items.items[1].decl, locals->items.items[1].sub, pair);
        CHECK(b && sv_eq_cstr(b->name, "b") && dcl_storage(cx, b, &s) && s.stored && !s.settable && !s.init);
    }
    CHECK(dcl_discriminator(cx, at(cx, "S.f()")) == NULL);
    const char *file = dcl_discriminator(cx, at(cx, "hidden()"));
    CHECK(file && strlen(file) == 33 && file[0] == '_');
    CHECK_STR(dcl_discriminator(cx, at(cx, "S.x")), file);

    const Dcl *t = at(cx, "T"), *role = NULL, *a = at(cx, "T.a"), *made = at(cx, "T.made()"), *old = at(cx, "T.old()");
    CHECK(dcl_attr(cx, &a->ast->attrs.items[0], t, 0, &role) == DCL_ATTR_WRAPPER && role == at(cx, "W"));
    CHECK(dcl_attr(cx, &made->ast->attrs.items[0], t, 0, &role) == DCL_ATTR_BUILDER && role == at(cx, "B"));
    CHECK(dcl_attr(cx, &old->ast->attrs.items[0], t, 0, &role) == DCL_ATTR_BUILT_IN);

    const char *why = NULL;
    static const char more[] = "var added: Int { 7 }";
    SourceFile *file_of_more = one_parse_decls(cx, sv_from_cstr(more), &why);
    if (CHECK(file_of_more && file_of_more->decl_count == 1)) {
        const Dcl *d = dcl_add_member(cx, t, file_of_more->decls[0], 0);
        DclList found;
        CHECK(d && dcl_lookup(cx, t, sv_from_cstr("added"), &found) && found.count == 1 && found.items[0] == d);
        CHECK_STR(ty_str(cx, dcl_type(cx, d)), "Swift.Int");
    }
    one_test_cx_free(cx);
}

/* ---- Reach ---- */

static void reach(void) {
    OneCx *cx = opened("import Foundation\nclass K: NSObject { @objc dynamic func d() {}\n override init() { super.init() }\n func f() {} }\n",
                       false, 6);
    cx->file = 0;
    CHECK(dcl_reach(cx, at(cx, "K.d()")) == DCL_OBJC);
    CHECK(dcl_home(cx, at(cx, "K.d()")) == DCL_HERE && dcl_home(cx, at(cx, "K.f()")) == DCL_HERE);
    CHECK(dcl_reach(cx, at(cx, "K.init()")) == DCL_HERE);
    CHECK(dcl_reach(cx, at(cx, "K.f()")) == DCL_HERE);
    cx->file = 1;
    CHECK(dcl_reach(cx, at(cx, "K.f()")) == DCL_SIBLING);
    CHECK(dcl_reach(cx, at(cx, "K.d()")) == DCL_OBJC && dcl_home(cx, at(cx, "K.d()")) == DCL_SIBLING);
    one_test_cx_free(cx);
}

int main(void) {
    isolation();
    inferred_isolation();
    objc_members();
    inits();
    storage();
    noncopyable_storage();
    types();
    places();
    reach();
    return check_done("facts of declarations");
}
