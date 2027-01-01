/*
 * test_broken.c: programs that are wrong, odd or large. Every question about every declaration has to come back, with an
 * answer or with "not known", in a time that grows with the size of the program and not faster.
 */
#include "prelude.h"

#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct Program { const char *name; const char *files[4]; } Program;

static OneCx *opened(const char *const *texts, uint32_t count, bool main_actor, uint32_t mode) {
    OneCx *cx = one_test_cx("M");
    OneOptions *options = (OneOptions *)(uintptr_t)cx->options;
    options->default_main_actor = main_actor;
    options->language_mode = mode;
    options->parse_as_library = true;
    CHECK(add_prelude(cx));
    OneFile *files = ONE_NEW_N(cx->module->arena, OneFile, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        files[i].path = one_printf(cx->module->arena, "File%u.swift", i);
        files[i].source = parse_text(cx, texts[i], strlen(texts[i]));
        if (!files[i].source) {
            one_test_cx_free(cx);
            return NULL;
        }
    }
    cx->module->files = files;
    cx->module->file_count = count;
    for (uint32_t i = 0; i < count; i++) (void)dcl_add_names(cx, files[i].source, i);
    for (uint32_t i = 0; i < count; i++) (void)dcl_add_members(cx, files[i].source, i);
    (void)dcl_infer_all(cx);
    return cx;
}

static OneCx *opened_one(const char *text) {
    return opened(&text, 1, false, 6);
}

/* Every question of dcl.h about `d`. The answers must not change when they are asked for again. */
static void ask(OneCx *cx, const Dcl *d) {
    const GenSig *sig, *sig_again;
    const DclParam *params, *params_again;
    uint32_t count, count_again;
    DclStorage storage;
    DclList list;
    const Ty *super;
    const StrView *texts;
    const bool has_sig = dcl_sig(cx, d, &sig);
    CHECK(dcl_sig(cx, d, &sig_again) == has_sig && (!has_sig || sig == sig_again));
    const Ty *type = dcl_type(cx, d);
    CHECK(type && dcl_type(cx, d) == type);
    const bool has_params = dcl_params(cx, d, &params, &count);
    CHECK(dcl_params(cx, d, &params_again, &count_again) == has_params && params == params_again && count == count_again);
    (void)dcl_storage(cx, d, &storage);
    const DclIso iso = dcl_isolation(cx, d);
    CHECK(dcl_isolation(cx, d).kind == iso.kind);
    if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) {
        for (uint32_t a = 0; a < DCL_ACC_COUNT; a++) (void)dcl_accessor(cx, d, (DclAcc)a);
    }
    (void)dcl_self_param(cx, d);
    (void)dcl_reach(cx, d);
    if (d->kind != DCL_PARAM) CHECK(dcl_full_name(cx, d) != NULL);       /* the function in front of each would be printed anew */
    (void)dcl_discriminator(cx, d);
    (void)dcl_local_index(cx, d);
    (void)dcl_semantics(cx, d, &texts, &count);
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION) (void)dcl_members(cx, d, &list);
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) (void)dcl_superclass(cx, d, &super);
    if (d->kind == DCL_PROTOCOL) {
        const GenReq *reqs;
        (void)dcl_proto_reqs(cx, d, &reqs, &count);
    }
}

static void ask_all(OneCx *cx) {
    const DclTable *t = dcl_table(cx);
    for (uint32_t i = 0; i < t->all.count; i++) {
        if (t->all.items[i]->d.image == 0) ask(cx, &t->all.items[i]->d);
    }
}

/* ---- Circles and nonsense ---- */

static const Program circles[] = {
    {"a class inside its subclass", {"class X: A.B { override func f() {} }\nclass A: A.B { class B: A { func f() {} } }\nclass C: P, D { override func f() {} }\nprotocol P: D {}\nclass D: C {}\nprotocol Q: E { func q() }\nclass E: Q { func q() {} }\nclass F: E, Missing { override func q() {} }\n"}},
    {"classes", {"class A: B { func f() {}\n var v: Int = 1 }\nclass B: A { override func f() {} }\n"
                 "class C: A { override func g() {}\n override var w: Int { 1 }\n deinit {} }\nclass D: C {}\n"}},
    {"class of itself", {"class K: K { override init() {}\n override func f() {} }\nclass L: K { required init(a: Int) {} }\n"}},
    {"three classes in three files", {"class A: B { override func f() {} }\n", "class B: C { init(a: Int) {} }\n", "class C: A { func f() {} }\nclass Out: A { override func q() {} }\n"}},
    {"generic classes", {"class A<T>: B<A<T>> { func f(_ t: T) {} }\nclass B<T>: A<B<T>> { override func f(_ t: B<T>) {} }\n"}},
    {"protocols", {"protocol P: Q { func f() }\nprotocol Q: P { associatedtype T: P }\nstruct S: P { func f() {} }\nextension P { func g(_ t: T) {} }\n"}},
    {"aliases", {"typealias A = B\ntypealias B = A\nstruct S: A { var a: A }\nextension A { func f() {} }\nfunc f<T: A>(_ t: T) {}\n"}},
    {"alias of itself", {"typealias A = A & A\nstruct S: A {}\nprotocol P: A {}\nfunc f<T: A>(_ t: A) {}\n"}},
    {"compositions", {"typealias A = B & C & B\ntypealias B = C & A & C\ntypealias C = A & B & A\nclass S: A {}\nprotocol P: B, C {}\n"}},
    {"member aliases", {"struct A { typealias X = B.X }\nstruct B { typealias X = A.X }\nextension A.X { func f() {} }\nfunc f(_ x: A.X) {}\nclass C: A.X {}\n"}},
    {"extension inside its own extension", {"extension A.B { struct C {} }\nextension A.B.C { struct D {} }\nextension A { struct B {} }\nstruct A {}\nfunc f(_ x: A.B.C.D) {}\n"}},
    {"constraints", {"struct S<T: S<T>> { var t: T }\nfunc f<T: U, U: T>(_ t: T) {}\nfunc g<T>(_ t: T) where T == T.X, T.X == T {}\nprotocol P { associatedtype X: P where X.X == X }\nfunc h<T: P>(_ t: T.X.X.X) {}\n"}},
    {"associated types", {"protocol P { associatedtype A = B\n associatedtype B = A }\nstruct S: P { typealias A = B\n typealias B = A\n func f(_ a: A) -> B { a } }\n"}},
    {"types around", {"struct S { var s: S\n enum E: E { case e(E) }\n class S: S {}\n typealias T = S.T }\n"}},
    {"enum of itself", {"enum E: E { case a }\nindirect enum F { case f(F, () -> F) }\nactor A: A {}\n"}},
    {"names twice", {"struct S {}\nstruct S { var a: Int }\nclass S {}\nextension S { func f() {} }\nfunc f(_ s: S) {}\nvar a = 1, a = 2\nprotocol S {}\nclass C: S {}\n"}},
    {"nothing there", {"class C: Missing { override init() {}\n override func f() {} }\nextension Missing { func f() {} }\n@Missing struct S: Missing.Too { @Missing var a: Missing<Int> }\nfunc f<T: Missing>(_ t: T) -> T.Gone { t }\n"}},
    {"empty", {"", "\n\n// only a comment\n", "/* */", "struct Alone {}"}},
};

static const Program odd[] = {
    {"extensions of everything", {"extension Int? { func a() {} }\nextension [Int] { func b() {} }\nextension [String: Int] { func c() {} }\nextension Any {}\nextension (Int, Int) {}\nextension (() -> Void) {}\nextension Array<Array<Int>>.Element {}\n"}},
    {"numbers", {"struct N<T> {}\nfunc f(_ a: N<99999999999999999999999>, _ b: N<-5>) {}\n", NULL}},
    {"attributes", {"@available(iOS, unavailable\n) func a() {}\nvar b: Int = 1\nstruct S { var c: Int { @storageRestrictions(initializes: c, accesses: a) init {} get { 1 } } }\n@A.B.C<D> func e() {}\n"}},
    {"raw layouts", {"@_rawLayout() struct B: ~Copyable {}\n@_rawLayout(like:) struct C: ~Copyable {}\n@_rawLayout(size: 99999999999, alignment: 1) struct D: ~Copyable {}\n@_rawLayout(likeArrayOf: [Int], count: ) struct E: ~Copyable {}\n@_rawLayout(like: Int, movesAsLike) struct F: ~Copyable {}\n"}},
    {"names", {"struct `struct` { var `var`: Int\n func `init`() {}\n init(`in`: Int) { `var` = 1 } }\nfunc \xE2\x8A\x95(a: Int, b: Int) -> Int { a }\nfunc \xF0\x9F\x99\x82(\xF0\x9F\x99\x82: Int) {}\nlet \xC3\xA9t\xC3\xA9 = 1\nfunc `hello world`(`a b` c: Int) {}\n"}},
    {"patterns", {"let ((a, b), c): ((Int, String), Bool) = ((1, \"\"), true)\nlet (_, _) = (1, 2)\nvar (d, (e)): (Int, Int)\nstruct S { let (x, y) = (1, 2)\n var z, w: Int\n var (p, q): (Int, Int) = (1, 2) }\n"}},
};

static void each_program(const Program *programs, size_t count) {
    for (size_t i = 0; i < count; i++) {
        uint32_t files = 0;
        while (files < 4 && programs[i].files[files]) files++;
        fflush(NULL);
        const pid_t child = fork();                      /* a circle that is followed for ever is a failure of one program */
        if (!child) {
            alarm(3);
            checks_run = checks_failed = 0;
            for (uint32_t mode = 5; mode <= 6; mode++) {
                OneCx *cx = opened(programs[i].files, files, mode == 5, mode);
                if (!cx) _exit(3);
                ask_all(cx);
                one_test_cx_free(cx);
            }
            fflush(NULL);
            _exit(checks_failed != 0);
        }
        int status = 0;
        (void)waitpid(child, &status, 0);
        const bool unread = WIFEXITED(status) && WEXITSTATUS(status) == 3;
        if (unread) printf("does not parse: %s\n", programs[i].name);
        if (!CHECK(status == 0 || unread)) {
            fprintf(stderr, "    %s: %s %d\n", programs[i].name, WIFSIGNALED(status) ? "signal" : "exit", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
        }
    }
}

/* ---- Order ---- */

static uint32_t count_kind(DclList l, DclKind kind, const Dcl **last) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < l.count; i++) {
        if (l.items[i]->kind != kind) continue;
        n++;
        *last = l.items[i];
    }
    return n;
}

/* The inits that nobody wrote are the same declarations wherever the superclass stands. */
static void order_of_classes(void) {
    static const Program orders[] = {
        {"base last", {"class D: B {}\nclass B { var x: Int = 1 }\n"}},
        {"base first", {"class B { var x: Int = 1 }\nclass D: B {}\n"}},
        {"base in a later file", {"class D: B {}\n", "class B { var x: Int = 1 }\n"}},
        {"base in an earlier file", {"class B { var x: Int = 1 }\n", "class D: B {}\n"}},
    };
    for (size_t i = 0; i < sizeof orders / sizeof orders[0]; i++) {
        OneCx *cx = opened(orders[i].files, orders[i].files[1] ? 2 : 1, false, 6);
        const Dcl *b = dcl_find_type(cx, "M", "B"), *d = dcl_find_type(cx, "M", "D"), *of_b = NULL, *of_d = NULL, *gone = NULL;
        DclList in_b, in_d;
        bool ok = CHECK(b && d && dcl_members(cx, b, &in_b) && dcl_members(cx, d, &in_d));
        ok = ok && CHECK(count_kind(in_b, DCL_INIT, &of_b) == 1 && count_kind(in_d, DCL_INIT, &of_d) == 1);
        ok = ok && CHECK(count_kind(in_b, DCL_DEINIT, &gone) == 1 && count_kind(in_d, DCL_DEINIT, &gone) == 1);
        ok = ok && CHECK(dcl_rec(of_d)->facts->base_init == of_b);
        uint32_t made = 0;
        const DclTable *t = dcl_table(cx);
        for (uint32_t k = 0; k < t->all.count; k++) made += t->all.items[k]->d.kind == DCL_INIT && t->all.items[k]->d.parent == b;
        ok = ok && CHECK(made == 1);
        if (!ok) fprintf(stderr, "    %s\n", orders[i].name);
        one_test_cx_free(cx);
    }
}

/* A class inside its own superclass: that one is still being entered when its inits are asked for. */
static void class_in_its_superclass(void) {
    OneCx *cx = opened_one("class B<T> { var x: Int = 1\n init(t: T) {}\n struct In { var y: Int\n class D: B<Int> { var z: Int = 1 } }\n class E: B<T> {} }\n");
    static const struct { const char *name; uint32_t inits; } types[] = {{"B", 1}, {"B.In", 1}, {"B.In.D", 1}, {"B.E", 1}};
    const Dcl *of_b = NULL, *init = NULL;
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        const Dcl *d = dcl_find_type(cx, "M", types[i].name);
        DclList l;
        if (!CHECK(d && dcl_members(cx, d, &l) && count_kind(l, DCL_INIT, &init) == types[i].inits)) {
            fprintf(stderr, "    %s\n", types[i].name);
        } else if (d->kind == DCL_CLASS) {
            if (!of_b) of_b = init;
            else CHECK(dcl_rec(init)->facts->base_init == of_b);
        }
    }
    one_test_cx_free(cx);
}

/* ---- Which member is overridden ---- */

static const char *type_of_base(OneCx *cx, const char *type, const char *name) {
    const Dcl *d = dcl_find(cx, "M", type, name, NULL);
    bool known;
    const Dcl *base = d ? dcl_override_base(cx, d, &known) : NULL;
    if (!CHECK(d)) return "";
    return base ? one_printf(cx->arena, "%s %s", dcl_full_name(cx, base), ty_str(cx, dcl_type(cx, base))) : known ? "none" : "not known";
}

static void overridden(void) {
    OneCx *cx = opened_one("class A { func f(_ x: String) {}\n func g() -> A { self }\n func h(_ x: Int) {}\n func h(_ x: String) {}\n var v: Int { 1 } }\n"
                           "class B: A { func f(_ x: Int) {}\n override func g() -> B { self } }\n"
                           "class C: B { override func f(_ x: String) {}\n override func g() -> C { self }\n override func h(_ x: String) {}\n"
                           " override var v: Int { 2 } }\n"
                           "class G<T> { func f(_ t: T) {}\n func k(_ t: T) {}\n func k(_ t: Bool) {} }\nclass H: G<Int> { override func f(_ t: Int) {}\n override func k(_ t: Int) {} }\n"
                           "class W1 { func f(_ x: W1) {} }\nclass W2: W1 { func f(_ x: Int) {} }\nclass W3: W2 { override func f(_ x: W1?) {} }\n");
    CHECK_STR(type_of_base(cx, "C", "f(_:)"), "M.A.f(_:) (Swift.String) -> ()");
    CHECK_STR(type_of_base(cx, "C", "g()"), "M.B.g() () -> M.B");
    CHECK_STR(type_of_base(cx, "C", "h(_:)"), "M.A.h(_:) (Swift.String) -> ()");
    CHECK_STR(type_of_base(cx, "C", "v"), "M.A.v Swift.Int");
    CHECK_STR(type_of_base(cx, "H", "f(_:)"), "M.G.f(_:) ($0_0) -> ()");
    const char *k = type_of_base(cx, "H", "k(_:)");
    CHECK(!strcmp(k, "not known") || !strcmp(k, "M.G.k(_:) ($0_0) -> ()"));
    const char *w = type_of_base(cx, "W3", "f(_:)");
    CHECK(!strcmp(w, "not known") || !strcmp(w, "M.W1.f(_:) (M.W1) -> ()"));
    one_test_cx_free(cx);
}

/* ---- @available ---- */

static void unavailable(void) {
    OneCx *cx = opened_one("@available(macOS, unavailable, message: \"use iOS instead\") func a() {}\n"
                           "@available(*, unavailable) func b() {}\n@available(iOS, unavailable, message: \"no\") func c() {}\n"
                           "@available(\n    iOS,\n    unavailable\n) func d() {}\n@available(*, deprecated, message: \"it is unavailable * soon\") func e() {}\n"
                           "@available(iOS 13, *) func f() {}\n@available(iOS,unavailable) func g() {}\n@available(iOSApplicationExtension, unavailable) func h() {}\n"
                           "@available(*, unavailable, renamed: \"b()\") func i() {}\n@available(watchOS, unavailable) @available(tvOS, unavailable) func j() {}\n");
    static const struct { const char *name; bool gone; } cases[] = {
        {"a()", false}, {"b()", true}, {"c()", true}, {"d()", true}, {"e()", false}, {"f()", false}, {"g()", true}, {"h()", false}, {"i()", true}, {"j()", false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const Dcl *d = dcl_find(cx, "M", "", cases[i].name, NULL);
        if (!CHECK(d && ((d->flags & DCL_F_UNAVAILABLE) != 0) == cases[i].gone)) fprintf(stderr, "    %s\n", cases[i].name);
    }
    one_test_cx_free(cx);
}

/* ---- Large programs ---- */

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

typedef void (*Generate)(OneText *out, uint32_t n);

static void many_types(OneText *o, uint32_t n) {
    one_text(o, "protocol P { associatedtype T\n func f(_ t: T) -> Int }\n");
    for (uint32_t i = 0; i < n; i++) {
        one_text(o, "struct S%u<A>: P { typealias T = A\n var a: Int = 1\n var b: [S%u<String>]\n func f(_ t: T) -> Int { 1 }\n init?(x: Int) { return nil } }\n", i, i ? i - 1 : 0);
    }
}
static void many_extensions(OneText *o, uint32_t n) {
    one_text(o, "struct S { struct In {} }\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, "extension S { func f%u(_ x: In) -> S { self }\n static let c%u: Int = 1 }\n", i, i);
}
static void many_conformances(OneText *o, uint32_t n) {
    one_text(o, "struct S {}\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, "protocol P%u { func f%u() }\nextension S: P%u { func f%u() {} }\n", i, i, i, i);
}
static void many_overloads(OneText *o, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) one_text(o, "struct S%u {}\nfunc == (a: S%u, b: S%u) -> Bool { true }\nfunc f(_ a: S%u) {}\n", i, i, i, i);
}
static void class_chain(OneText *o, uint32_t n) {
    for (uint32_t i = n; i-- > 1;) one_text(o, "class C%u: C%u { override func f() {}\n func g%u() {} }\n", i, i - 1, i);
    one_text(o, "class C0 { var x: Int = 1\n func f() {} }\n");
}
static void many_subclasses(OneText *o, uint32_t n) {
    one_text(o, "@objc protocol OP { func q() }\nclass B: NSObject, OP { init(a: Int) {}\n func f() {}\n func q() {} }\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, "@objcMembers class C%u: B { override func f() {}\n var v%u: Int = 1 }\n", i, i);
}
static void many_fields(OneText *o, uint32_t n) {
    one_text(o, "struct S {\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, " var a%u: Int\n", i);
    one_text(o, "}\nenum E {\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, " case a%u(Int)\n", i);
    one_text(o, "}\n");
}
static void many_locals(OneText *o, uint32_t n) {
    one_text(o, "func f() {\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, " do { let x = %u\n struct L%u { var a: L%u? }\n func g(_ l: L%u) {} }\n", i, i, i, i);
    one_text(o, "}\n");
}
static void one_long_case(OneText *o, uint32_t n) {
    one_text(o, "enum E { case a0");
    for (uint32_t i = 1; i < n; i++) one_text(o, ", a%u", i);
    one_text(o, " }\nstruct S { var b0");
    for (uint32_t i = 1; i < n; i++) one_text(o, ", b%u", i);
    one_text(o, ": Int }\n");
}

static size_t lines_of(const char *text) {
    size_t n = 0;
    for (; *text; text++) n += *text == '\n';
    return n;
}

static void repeat(OneText *o, const char *text, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) one_text(o, "%s", text);
}
static void deep_arguments(OneText *o, uint32_t n) {
    one_text(o, "struct N<T> { struct I<U> {} }\nvar a: ");
    repeat(o, "N<", n);
    one_text(o, "Int");
    repeat(o, ">", n);
    one_text(o, "\nvar b: ");
    repeat(o, "[(Int, ", n);
    one_text(o, "Int");
    repeat(o, ")]", n);
    one_text(o, "\nfunc f<T>(_ x: ");
    repeat(o, "N<T>.I<", n);
    one_text(o, "T");
    repeat(o, ">", n);
    one_text(o, ") {}\n");
}
static void deep_types(OneText *o, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) one_text(o, "struct S%u<T%u> { var v%u: T%u?\n func f(_ x: T%u) -> S%u { self }\n", i, i, i, i, i / 2, i / 2);
    repeat(o, "}\n", n);
}
static void deep_functions(OneText *o, uint32_t n) {
    one_text(o, "func f(_ x: ");
    repeat(o, "((Int) -> ", n);
    one_text(o, "Int");
    repeat(o, ")", n);
    one_text(o, ") {}\n");
}
static void protocol_chain(OneText *o, uint32_t n) {
    for (uint32_t i = n; i-- > 0;) one_text(o, "protocol P%u: P%u { func f%u(_ x: X) }\n", i + 1, i, i);
    one_text(o, "protocol P0 { associatedtype X }\nstruct S: P%u { typealias X = Int }\n", n);
}
static void alias_chain(OneText *o, uint32_t n) {
    for (uint32_t i = n; i-- > 0;) one_text(o, "typealias A%u = A%u\nstruct S%u: C%u { var v: A%u }\ntypealias C%u = C%u & P%u\nprotocol P%u {}\n", i + 1, i, i, i, i, i + 1, i, i, i);
    one_text(o, "typealias A0 = Int\nprotocol C0 {}\n");
}
static void same_names(OneText *o, uint32_t n) {
    one_text(o, "struct S {\n");
    for (uint32_t i = 0; i < n; i++) one_text(o, " struct T%u {}\n func f(_ x: T%u) {}\n init(_ x: T%u) {}\n subscript(x: T%u) -> Int { 1 }\n", i, i, i, i);
    one_text(o, "}\n");
}

static double time_of(Generate make, uint32_t n) {
    OneCx *holder = one_test_cx("M");
    OneText text = {.arena = holder->arena};
    make(&text, n);
    const char *source = text.items;
    OneCx *cx = one_test_cx("M");
    ((OneOptions *)(uintptr_t)cx->options)->parse_as_library = true;
    (void)add_prelude(cx);
    SourceFile *file = parse_text(cx, source, strlen(source));
    double spent = 0;
    if (!file) {
        printf("  %7u: too deep for the parser\n", n);
    } else {
        cx->source->decls = file->decls;
        cx->source->decl_count = file->decl_count;
        const double start = seconds();
        (void)dcl_add_source(cx, file, 0);
        const double entered = seconds();
        (void)dcl_infer_all(cx);
        const double inferred = seconds();
        ask_all(cx);
        spent = seconds() - start;
        printf("  %7u: %6zu lines, enter %.1f ms, infer %.1f, ask %.1f\n", n, lines_of(source), (entered - start) * 1e3, (inferred - entered) * 1e3, (seconds() - inferred) * 1e3);
    }
    one_test_cx_free(cx);
    one_test_cx_free(holder);
    return spent;
}

static void large(uint32_t scale) {
    static const struct { const char *name; Generate make; uint32_t n; } cases[] = {
        {"types", many_types, 2000}, {"extensions of one type", many_extensions, 2000}, {"conformances of one type", many_conformances, 500},
        {"overloads of one name", many_overloads, 2000}, {"a chain of classes", class_chain, 250}, {"subclasses", many_subclasses, 2000},
        {"fields and cases", many_fields, 4000}, {"declarations in one body", many_locals, 1000}, {"names in one declaration", one_long_case, 2000},
        {"overloads in one type", same_names, 1000}, {"a chain of protocols", protocol_chain, 100}, {"a chain of aliases", alias_chain, 100},
        {"types inside types", deep_types, 60}, {"arguments inside arguments", deep_arguments, 100}, {"functions inside functions", deep_functions, 100},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        printf("%s\n", cases[i].name);
        const double small = time_of(cases[i].make, cases[i].n / 4 * scale), big = time_of(cases[i].make, cases[i].n * scale);
        if (small > 0 && big > 0) printf("  four times as much takes %.1f times as long\n", big / small);
    }
}

/* ---- Programs with words exchanged, left out or doubled ---- */

typedef struct Pieces { ONE_VEC(StrView) items; } Pieces;

static void cut(Arena *arena, const char *text, Pieces *out) {
    while (*text) {
        size_t n = 1;
        if (dcl_is_word_char(*text)) while (dcl_is_word_char(text[n])) n++;
        *ONE_PUSH(arena, &out->items) = sv_make(text, (uint32_t)n);
        text += n;
    }
}

static uint32_t next_random(uint64_t *state) {
    *state = *state * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)(*state >> 33);
}

static const char *changed(Arena *arena, const Pieces *p, uint64_t seed) {
    OneText text = {.arena = arena};
    uint64_t state = seed * 2654435761u + 1;
    StrView *items = ONE_NEW_N(arena, StrView, p->items.count + 1);
    memcpy(items, p->items.items, p->items.count * sizeof *items);
    for (uint32_t n = 1 + next_random(&state) % 4; n; n--) {
        const uint32_t to = next_random(&state) % p->items.count, how = next_random(&state) % 4;
        uint32_t from = next_random(&state) % p->items.count;
        const bool word = dcl_is_word_char(items[to].ptr[0]);
        for (uint32_t i = 0; i < 64 && dcl_is_word_char(items[from].ptr[0]) != word; i++) from = next_random(&state) % p->items.count;
        const StrView old = items[to];
        items[to] = how ? items[from] : sv_make("", 0);
        if (how == 1) items[from] = old;
    }
    for (uint32_t i = 0; i < p->items.count; i++) one_text_sv(&text, items[i]);
    return text.items;
}

static char *read_file(Arena *arena, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    OneText text = {.arena = arena};
    char part[4096];
    for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) one_text_sv(&text, sv_make(part, (uint32_t)n));
    fclose(f);
    return text.items;
}

static void change_one(const char *path, uint32_t from, uint32_t count) {
    OneCx *holder = one_test_cx("M");
    const char *source = read_file(holder->arena, path);
    Pieces pieces = {0};
    if (source) cut(holder->arena, source, &pieces);
    for (uint32_t seed = from; pieces.items.count && seed < from + count; seed++) {
        fflush(NULL);
        const pid_t child = fork();
        if (!child) {
            alarm(10);
            (void)freopen("/dev/null", "w", stdout);
            const char *text = changed(holder->arena, &pieces, seed);
            const int errors = dup(STDERR_FILENO);
            (void)freopen("/dev/null", "w", stderr);
            OneCx *probe = one_test_cx("M");
            const bool parses = parse_text(probe, text, strlen(text)) != NULL;
            fflush(stderr);
            (void)dup2(errors, STDERR_FILENO);
            if (!parses) _exit(9);
            OneCx *cx = opened_one(text);
            if (cx) ask_all(cx);
            fflush(NULL);
            _exit(checks_failed != 0);
        }
        int status = 0;
        (void)waitpid(child, &status, 0);
        checks_run += status == 0;
        if (status && !(WIFEXITED(status) && WEXITSTATUS(status) == 9)) {
            CHECK(!"a changed program");
            fprintf(stderr, "    %s %u: status %d\n", path, seed, status);
        }
    }
    one_test_cx_free(holder);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 4 && !strcmp(argv[1], "changed")) {                           /* changed <from> <count> <files> */
        for (int i = 4; i < argc; i++) change_one(argv[i], (uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]));
        return check_done("changed programs");
    }
    if (argc > 1) {
        large((uint32_t)atoi(argv[1]));
        return check_done("large programs");
    }
    each_program(circles, sizeof circles / sizeof circles[0]);
    each_program(odd, sizeof odd / sizeof odd[0]);
    order_of_classes();
    class_in_its_superclass();
    overridden();
    unavailable();
    return check_done("broken, odd and large programs");
}
