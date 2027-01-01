/*
 * test_conf_record.c - conformance descriptors and witness tables against the reference compiler.
 *
 * The program G below is compiled to assembly. This test describes its conformances by hand and writes an object with
 * their descriptors, tables and accessors. It then removes the same definitions from the assembly, so that everything
 * else in the program (witnesses, generic code, casts) uses ours. Both programs must print the same.
 *
 *     t src <dir>                     writes the sources and run.sh
 *     t obj <in.s> <out.s> <out.o>    writes our object, and the assembly without what the object defines
 *     t refuse                        checks that what cannot be matched is refused
 * `bash run.sh build`, `bash run.sh Onone` and `bash run.sh O` in <dir> build and compare; the last line says PASS or
 * FAIL. The parts take less than two minutes each.
 */
#include "conf.h"
#include "rt_source.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- The program ---- */

static const char k_evolving[] =
"public protocol RBase { func rb() -> Int }\n"
"public protocol RP: RBase { associatedtype A: RBase; func f() -> A; var n: Int { get set }; func d() -> Int }\n"
"extension RP { public func d() -> Int { 7 } }\n"
"public protocol RPlain { func p() -> Int }\n"
"public protocol RChain { associatedtype Sub: RChain; func depth() -> Int; func sub() -> Sub }\n";

static const char k_fixed[] =
"public protocol AP { func a() -> Int }\n"
"public struct AS { public var x: Int; public init(x: Int) { self.x = x } }\n";

static const char k_types[] =
"import R\nimport A\nimport Foundation\n"
"protocol P { func p() -> Int }\n"
"protocol P2: P { func q() -> Int }\n"
"protocol Q { associatedtype A: P; associatedtype B; func a() -> A }\n"
"protocol Q2: Q where A: P2, B: P {}\n"
"protocol CB: AnyObject { func c() -> Int }\n"
"protocol Named: CustomStringConvertible { func n() -> Int }\n"
"protocol Chain { associatedtype Sub: Chain; func depth() -> Int; func sub() -> Sub }\n"
"struct S: P2 { var x: Int; func p() -> Int { x }; func q() -> Int { x + 1 } }\n"
"public struct Pub: AP { public func a() -> Int { 4 } }\n"
"enum E: P { case a, b(Int); func p() -> Int { 5 } }\n"
"class C: P2, CB { func p() -> Int { 6 }; func q() -> Int { 7 }; func c() -> Int { 8 } }\n"
"class D: C { override func p() -> Int { 9 } }\n"
"class GC<T>: P, Q { var v: T; init(v: T) { self.v = v }; func p() -> Int { 1 }; func a() -> S { S(x: 1) }; typealias B = T }\n"
"class GD: GC<Int> { override func p() -> Int { 2 } }\n"
"extension NSObject: AP { public func a() -> Int { 11 } }\n"
"extension CGPoint: P { func p() -> Int { 13 } }\n"
"extension Date: P { func p() -> Int { 14 } }\n"
"extension Int: P2 { func p() -> Int { self }; func q() -> Int { self + 1 } }\n"
"extension Int: AP { public func a() -> Int { self } }\n"
"extension AS: RPlain { public func p() -> Int { x } }\n"
"extension AS: AP { public func a() -> Int { x } }\n"
"struct QS: Q { func a() -> S { S(x: 2) }; typealias B = [Int] }\n"
"struct QI: Q2 { func a() -> Int { 2 }; typealias B = Int }\n"
"struct Box<T> { var v: T }\n"
"extension Box: P where T: P { func p() -> Int { v.p() } }\n"
"extension Box: P2 where T: P2 { func q() -> Int { v.q() } }\n"
"struct QB: Q { func a() -> Box<Int> { Box(v: 2) }; typealias B = Box<String> }\n"
"struct Un<T>: P2 { func p() -> Int { 1 }; func q() -> Int { 2 } }\n"
"struct UA<T>: Q { func a() -> S { S(x: 3) }; typealias B = T }\n"
"struct UB<T: P>: Q { var v: T; func a() -> T { v }; typealias B = Int }\n"
"struct UC<T: P>: Q { var v: T; func a() -> Box<T> { Box(v: v) }; typealias B = [T] }\n"
"struct UD<T> { var v: T }\n"
"extension UD: Q where T: P2 { func a() -> Box<T> { Box(v: v) }; typealias B = T }\n"
"extension UD: Q2 where T: P2 {}\n"
"struct UE<T: Sequence> { var v: T }\n"
"extension UE: P where T.Element: P { func p() -> Int { v.reduce(0) { $0 + $1.p() } } }\n"
"struct UF<T, U> { var t: T; var u: U }\n"
"extension UF: P where T == Int, U: P { func p() -> Int { t + u.p() } }\n"
"struct UG<T> { var t: T }\n"
"extension UG: P where T: C { func p() -> Int { t.p() } }\n"
"extension Optional: P where Wrapped: P { func p() -> Int { self?.p() ?? 0 } }\n"
"extension Array: P where Element: P { func p() -> Int { reduce(0) { $0 + $1.p() } } }\n"
"struct RI: RP { func rb() -> Int { 1 }; func f() -> RI { self }; var n: Int { get { 1 } set {} } }\n"
"struct RJ<T: RBase>: RP { var t: T; func rb() -> Int { t.rb() }; func f() -> T { t }; var n: Int { get { 2 } set {} }; func d() -> Int { 3 } }\n"
"struct RK<T> { var t: T }\n"
"extension RK: RBase where T: RBase { func rb() -> Int { t.rb() } }\n"
"extension RK: RP where T: RBase { func f() -> RK<T> { self }; var n: Int { get { 2 } set {} } }\n"
"struct N: Named { func n() -> Int { 5 }; var description: String { \"N!\" } }\n"
"struct NG<T>: Named { var t: T; func n() -> Int { 6 }; var description: String { \"NG \\(t)\" } }\n"
"@MainActor class MA: @MainActor P { func p() -> Int { 21 } }\n";

static const char k_more[] =
"import R\n"
"struct UH<T> { var t: T }\n"
"extension UH: Q where T == S { func a() -> T { t }; typealias B = [T] }\n"
"protocol P3: P {}\n"
"protocol Q3: Q {}\n"
"class DX: C, P3 {}\n"
"class GX: GC<Int>, P3 {}\n"
"class GQ: GC<Int>, Q3 {}\n"
"class GR<U>: GC<[U]>, Q3 {}\n"
"@globalActor actor GA { static let shared = GA() }\n"
"struct IS: @GA P { nonisolated init() {}; @GA func p() -> Int { 22 } }\n"
"struct Holder<T> { struct Inner<U> { var u: U } }\n"
"extension Holder.Inner: P where T: P, U: P { func p() -> Int { u.p() } }\n"
"struct Sl<B: Chain>: Chain { var b: B; func depth() -> Int { b.depth() + 1 }; func sub() -> Sl<B> { self } }\n"
"struct Me: Chain { func depth() -> Int { 0 }; func sub() -> Sl<Me> { Sl(b: self) } }\n"
"struct Mg<T>: Chain { var t: T; func depth() -> Int { 10 }; func sub() -> Sl<Mg<T>> { Sl(b: self) } }\n"
"struct Rl<B: RChain>: RChain { var b: B; func depth() -> Int { b.depth() + 1 }; func sub() -> Rl<B> { self } }\n"
"struct Re: RChain { func depth() -> Int { 0 }; func sub() -> Rl<Re> { Rl(b: self) } }\n"
"struct Rg<T>: RChain { var t: T; func depth() -> Int { 10 }; func sub() -> Rl<Rg<T>> { Rl(b: self) } }\n"
"// Tables from code that conf_emit_table wrote. The second argument is what the reference compiler uses.\n"
"@_silgen_name(\"conf_test_table\") func conf_test_table(_ i: Int, _ expected: Int) -> Int\n"
"@_silgen_name(\"conf_test_generic\") func conf_test_generic<T: P2>(_ t: T.Type, _ i: Int, _ expected: Int) -> Int\n"
"func table<M>(_ m: M) -> Int { unsafeBitCast(m, to: (Int, Int).self).1 }\n";

static const char k_uses[] =
"import R\nimport A\nimport Foundation\n"
"@inline(never) func use<T: P>(_ t: T) -> Int { t.p() }\n"
"@inline(never) func use2<T: P2>(_ t: T) -> Int { use(t) * 100 + t.q() }\n"
"@inline(never) func useA<T: AP>(_ t: T) -> Int { t.a() }\n"
"@inline(never) func useC<T: CB>(_ t: T) -> Int { t.c() }\n"
"@inline(never) func useQ<T: Q>(_ t: T) -> String { \"\\(use(t.a())) \\(T.A.self) \\(T.B.self)\" }\n"
"@inline(never) func useQ2<T: Q2>(_ t: T) -> String { \"\\(use2(t.a())) \\(useQ(t)) \\(T.B.self is any P2.Type)\" }\n"
"@inline(never) func useRB<T: RBase>(_ t: T) -> Int { t.rb() }\n"
"@inline(never) func useR<T: RP>(_ t: T) -> String { var t = t; t.n += 1; return \"\\(useRB(t.f())) \\(useRB(t)) \\(t.n) \\(t.d()) \\(T.A.self)\" }\n"
"@inline(never) func useRPlain<T: RPlain>(_ t: T) -> Int { t.p() }\n"
"@inline(never) func useN<T: Named>(_ t: T) -> String { \"\\(t.n()) \\(t.description) \\(t)\" }\n"
"@inline(never) func chain<T: Chain>(_ t: T) -> String { \"\\(t.depth()) \\(t.sub().depth()) \\(t.sub().sub().depth()) \\(T.Sub.Sub.self)\" }\n"
"@inline(never) func rchain<T: RChain>(_ t: T) -> String { \"\\(t.depth()) \\(t.sub().depth()) \\(t.sub().sub().depth()) \\(T.Sub.Sub.self)\" }\n"
"@inline(never) func an(_ x: Any) -> String { \"\\((x as? any P)?.p() ?? -1) \\((x as? any P2)?.q() ?? -1) \\((x as? any AP)?.a() ?? -1)\" }\n"
"@inline(never) func anQ(_ x: Any) -> String { if let q = x as? any Q { return useQ(q) }; return \"no\" }\n"
"@inline(never) func anR(_ x: Any) -> String { if let q = x as? any RP { return useR(q) }; return \"no\" }\n"
"@inline(never) func boxed<T>(_ t: T) -> Any { t }\n"
"@inline(never) func deep<T: P2>(_ t: T) -> Int { use2(Box(v: Box(v: t))) + use([Optional(Box(v: t))]) }\n"
"@inline(never) func deepR<T: RBase>(_ t: T) -> String { useR(RK(t: RK(t: t))) + useR(RJ(t: RK(t: t))) }\n"
"@inline(never) func generic<T>(_ t: T) -> String { \"\\(use2(Un<T>())) \\(useQ(UA<T>())) \\(useN(NG(t: t))) \\(chain(Mg(t: t))) \\(rchain(Rg(t: t))) \\(useQ(GC(v: t)))\" }\n"
"@inline(never) func useP3<T: P3>(_ t: T) -> Int { use(t) }\n"
"@inline(never) func useQ3<T: Q3>(_ t: T) -> String { useQ(t) }\n"
"@inline(never) func grq<U>(_ u: U) -> String { useQ3(GR(v: [u])) }\n";

static const char k_main[] =
"import R\nimport A\nimport Foundation\n"
"@inline(never) func compare(_ tables: [Int]) -> String {\n"
"  tables.enumerated().map { conf_test_table($0, $1) == $1 && conf_test_table($0, $1) == $1 ? \"+\" : \"-\" }.joined() }\n"
"@inline(never) func compare<T: P2>(_ t: T.Type) -> String {\n"
"  [table(Box<T>.self as any P2.Type), table(Box<Box<T>>.self as any P.Type), table(UD<T>.self as any Q.Type), table(T?.self as any P.Type),\n"
"   table(Un<T>.self as any P2.Type), table(Box<Int>.self as any P.Type), table(UC<Box<T>>.self as any Q.Type)]\n"
"  .enumerated().map { conf_test_generic(t, $0, $1) == $1 ? \"+\" : \"-\" }.joined() }\n"
"@main struct Main { @MainActor static func main() {\n"
"  print(useQ(UH(t: S(x: 4))), anQ(UH(t: S(x: 5))), anQ(UH(t: 5)), useP3(DX()), useP3(GX(v: 1)), useQ3(GQ(v: 1)), anQ(GQ(v: 1)))\n"
"  print(grq(1), grq(\"s\"), useQ3(GR(v: [1.5])), anQ(GR(v: [E.a])), (boxed(IS()) as? any P) == nil)\n"
"  print(use2(S(x: 1)), useA(Pub()), use(E.a), use2(C()), use2(D()), useC(D()))\n"
"  print(use(GC(v: \"a\")), use(GD(v: 3)), useQ(GC(v: 1)), useQ(GD(v: 1)), useQ(GC(v: \"b\")))\n"
"  print(useA(NSObject()), useA(NSNumber(value: 1)), use(CGPoint(x: 0, y: 0)), use(Date()), use2(3), useA(3), useA(AS(x: 8)), useRPlain(AS(x: 9)))\n"
"  print(an(S(x: 1)), an(D()), an(\"x\"), an(3), an([1, 2]), an([\"x\"]), an(Optional(3) as Any), an(NSObject()), an(CGPoint(x: 0, y: 0)))\n"
"  print(use2(Box(v: 3)), use(Box(v: E.a)), an(boxed(Box(v: 3))), an(Box(v: E.a)), an(Box(v: \"x\")), an(Box(v: Box(v: D()))))\n"
"  print(useQ(QS()), useQ2(QI()), useQ(QB()), use2(Un<String>()), useQ(UA<Int>()), useQ(UB(v: 5)), useQ(UC(v: 5)), useQ2(UD(v: 5)))\n"
"  print(anQ(UD(v: 5)), anQ(UD(v: \"\")), anQ(UC(v: E.a)), anQ(QS()), anQ(GD(v: 1)), anQ(UA<String>()))\n"
"  print(an(UE(v: [1, 2])), an(UE(v: [\"\"])), an(UF(t: 1, u: 2)), an(UF(t: \"\", u: 2)), an(UF(t: 1, u: \"\")), an(UG(t: D())), an(UG(t: 1)))\n"
"  print(useR(RI()), useR(RJ(t: RI())), useR(RK(t: RI())), anR(RK(t: RI())), anR(RK(t: 1)), anR(RJ(t: RK(t: RI()))))\n"
"  print(use(Holder<Int>.Inner(u: 4)), an(Holder<String>.Inner(u: 4)), an(Holder<Int>.Inner(u: 4)))\n"
"  print(useN(N()), useN(NG(t: 1)), String(describing: NG(t: \"z\")), use(MA()), (boxed(MA()) as? any P)?.p() ?? -1)\n"
"  print(chain(Me()), chain(Sl(b: Me())), chain(Mg(t: 1)), rchain(Re()), rchain(Rl(b: Re())), rchain(Rg(t: 1)))\n"
"  print(deep(7), deep(D()), deepR(RI()), generic(1), generic(\"s\"), generic([Me()]))\n"
"  print(compare([table(S.self as any P2.Type), table(D.self as any P.Type), table(Box<Int>.self as any P2.Type), table(Box<Box<Int>>.self as any P.Type),\n"
"    table(N.self as any Named.Type), table(NG<Int>.self as any Named.Type), table(GD.self as any Q.Type), table(GQ.self as any Q3.Type), table([Int?].self as any P.Type),\n"
"    table(Me.self as any Chain.Type), table(Rg<Int>.self as any RChain.Type), table(UH<S>.self as any Q.Type), table(QB.self as any Q.Type), table(RK<RK<RI>>.self as any RP.Type)]))\n"
"  print(compare(Int.self), compare(D.self), compare(Box<Int>.self))\n"
"} }\n";

static const char k_expected[] =
"long conf_test_table(long i, long expected) { return expected; }\n"
"long conf_test_generic(void *t, long i, long expected) { return expected; }\n";

static const char k_run[] =
"# usage: run.sh build | Onone | O\n"
"set -e\n"
"cd \"$(dirname \"$0\")\"\n"
"export TMPDIR=$PWD/tmp; mkdir -p tmp\n"
"if [ \"$1\" = build ]; then\n"
"  swiftc -parse-as-library -enable-library-evolution -emit-module -emit-library -module-name R R.swift -o libR.dylib\n"
"  swiftc -parse-as-library -emit-module -emit-library -module-name A A.swift -o libA.dylib\n"
"  echo built; exit 0\n"
"fi\n"
"o=$1\n"
"swiftc -swift-version 6 -suppress-warnings -parse-as-library -enable-testing -module-name G -I. -emit-assembly -$o -wmo types.swift more.swift uses.swift main.swift -o $o.s\n"
"./t obj $o.s $o.new.s $o.conf.o\n"
"clang -c $o.s -o $o.ref.o; clang -c $o.new.s -o $o.new.o\n"
"L=\"-L. -lR -lA -framework Foundation -Xlinker -rpath -Xlinker $PWD\"\n"
"swiftc $o.ref.o expected.c -o $o.ref $L; swiftc $o.new.o $o.conf.o -o $o.new $L\n"
"r=0; perl -e 'alarm 10; exec @ARGV' ./$o.ref > $o.ref.txt 2>&1 || echo \"reference exits $?\"\n"
"perl -e 'alarm 10; exec @ARGV' ./$o.new > $o.new.txt 2>&1 || { r=$?; echo \"ours exits $r\"; }\n"
"diff $o.ref.txt $o.new.txt || r=1\n"
"wc -l < $o.ref.txt; if [ $r = 0 ] && [ -s $o.ref.txt ]; then echo \"PASS $o\"; else echo \"FAIL $o\"; exit 1; fi\n";

/* ---- Descriptions ---- */

static Arena g_arena;
static CgModule g_mod;
static RtEmit g_emit;
static RtDecl *g_module, *g_evolving, *g_fixed;

static void die(const char *what) {
    fprintf(stderr, "test_conf_record: %s%s%s\n", what, g_emit.error ? ": " : "", g_emit.error ? g_emit.error : "");
    exit(1);
}

#define NEW(T) ARENA_ALLOC(&g_arena, T)
#define NEWN(T, n) ARENA_ALLOC_N(&g_arena, T, (n) ? (n) : 1)

static RtDecl *make(RtDeclKind kind, RtOrigin origin, const char *name, const RtDecl *parent) {
    RtDecl *d = NEW(RtDecl);
    d->kind = kind;
    d->origin = origin;
    d->name = name;
    d->parent = parent;
    d->access = origin == RT_ORIGIN_FILE ? RT_ACCESS_INTERNAL : RT_ACCESS_PUBLIC;
    return d;
}

static const RtType *param(unsigned depth, unsigned index) { return rt_type_param(&g_emit, depth, index); }

static const RtType *apply(const RtDecl *d, size_t n, ...) {
    const RtType *args[4];
    va_list ap;
    va_start(ap, n);
    for (size_t i = 0; i < n; i++) args[i] = va_arg(ap, const RtType *);
    va_end(ap);
    return rt_type_apply(&g_emit, d, args, n);
}

static const RtType *member(const RtType *base, const RtDecl *proto, const char *name) {
    RtType *t = NEW(RtType);
    t->kind = RT_TY_ASSOC;
    t->result = base;
    t->proto = proto;
    t->name = name;
    return t;
}

static RtRequirement conforms(const RtType *subject, const RtDecl *proto) {
    return (RtRequirement){ .kind = RT_REQ_CONFORMS, .subject = subject, .proto = proto };
}

static RtDecl *standard(const char *name) {
    const RtDecl *d = rt_std_decl(&g_emit, name);
    if (!d) die(name);
    return (RtDecl *)(uintptr_t)d;
}

static RtGenericSig signature(unsigned outer, unsigned inner, size_t n, const RtRequirement *reqs) {
    unsigned *counts = NEWN(unsigned, 2);
    RtRequirement *copy = NEWN(RtRequirement, n);
    counts[0] = outer;
    counts[1] = inner;
    if (n) memcpy(copy, reqs, n * sizeof(*copy));
    return (RtGenericSig){ counts, inner ? 2 : outer ? 1 : 0, copy, n, NULL };
}
#define SIG(outer, inner, ...) signature(outer, inner, sizeof((RtRequirement[]){ __VA_ARGS__ }) / sizeof(RtRequirement), \
                                         (RtRequirement[]){ __VA_ARGS__ })

typedef struct {
    ConfProtocol p;
    ConfRequirement members[8];
    ConfAssociated assocs[4];
    RtRequirement reqs[4];
    RtDecl *decl;
} Proto;

static Proto *protocol(RtOrigin origin, const char *name, const RtDecl *module) {
    Proto *p = NEW(Proto);
    p->decl = make(RT_DECL_PROTOCOL, origin, name, module);
    p->decl->resilient = module == g_evolving;
    p->p.decl = p->decl;
    p->p.members = p->members;
    p->p.assocs = p->assocs;
    p->p.reqs = p->reqs;
    return p;
}

static void requires(Proto *p, const RtType *subject, const RtDecl *proto) {
    p->reqs[p->p.nreqs++] = conforms(subject, proto);
    if (subject->kind != RT_TY_PARAM) return;
    const RtDecl **up = NEWN(const RtDecl *, p->decl->ninherited + 1);
    for (size_t i = 0; i < p->decl->ninherited; i++) up[i] = p->decl->inherited[i];
    up[p->decl->ninherited++] = proto;
    p->decl->inherited = up;
}

static const RtType *associated(Proto *p, const char *name) {
    const char **names = NEWN(const char *, p->p.nassocs + 1);
    for (size_t i = 0; i < p->p.nassocs; i++) names[i] = p->assocs[i].name;
    names[p->p.nassocs] = name;
    p->assocs[p->p.nassocs++].name = name;
    p->decl->assoc_names = names;
    p->decl->nassoc = p->p.nassocs;
    return member(param(0, 0), p->decl, name);
}

static void method(Proto *p, const char *name, const RtType *result) {
    RtDecl *d = make(RT_DECL_FUNC, p->decl->origin, name, p->decl);
    RtType *t = NEW(RtType);
    t->kind = RT_TY_FUNC;
    t->result = result;
    d->type = t;
    p->members[p->p.nmembers++] = (ConfRequirement){ .kind = RT_M_METHOD, .member = d };
}

static void property(Proto *p, const char *name, const RtType *type, bool settable) {
    RtDecl *d = make(RT_DECL_VAR, p->decl->origin, name, p->decl);
    d->type = type;
    for (int i = 0; i < (settable ? 3 : 1); i++)
        p->members[p->p.nmembers++] = (ConfRequirement){
            .kind = i == 0 ? RT_M_GETTER : i == 1 ? RT_M_SETTER : RT_M_MODIFY, .member = d };
}

/* All conformances of the program, so that one finds another. */
static ConfConformance *g_conf[128];
static size_t g_nconf;

static const ConfConformance *lookup(const RtDecl *type, const RtDecl *proto) {
    for (const RtDecl *d = type; d; d = d->superclass ? d->superclass->decl : NULL)
        for (size_t i = 0; i < g_nconf; i++)
            if (g_conf[i]->type->decl == d && g_conf[i]->proto->decl == proto) return g_conf[i];
    return NULL;
}

static const RtType *lookup_member(const ConfConformance *c, const char *name) {
    for (size_t i = 0; i < c->proto->nassocs; i++)
        if (strcmp(c->proto->assocs[i].name, name) == 0) return c->assoc_types[i];
    for (size_t i = 0; i < c->proto->nreqs; i++) {
        const ConfConformance *base = c->proto->reqs[i].subject->kind == RT_TY_PARAM
            ? lookup(c->type->decl, c->proto->reqs[i].proto) : NULL;
        const RtType *t = base ? lookup_member(base, name) : NULL;
        if (t) return t;
    }
    return NULL;
}

/* `sig` is NULL when the conformance has no conditions of its own; `conditions` counts from the end of its list. */
static ConfConformance *conform(const RtDecl *type, const Proto *p, const RtGenericSig *sig, size_t conditions,
                                size_t nassoc, ...) {
    ConfConformance *c = NEW(ConfConformance);
    const RtType **types = NEWN(const RtType *, nassoc);
    va_list ap;
    va_start(ap, nassoc);
    for (size_t i = 0; i < nassoc; i++) types[i] = va_arg(ap, const RtType *);
    va_end(ap);
    if (nassoc != p->p.nassocs) die("wrong number of associated types");
    RtDecl *context = make(RT_DECL_EXTENSION, RT_ORIGIN_FILE, NULL, g_module);
    context->extended = type;
    c->type = rt_type_of_decl(&g_emit, type);
    c->proto = &p->p;
    c->context = context;
    c->sig = sig ? sig : type->sig.ndepths ? &type->sig : NULL;
    if (sig) context->sig = *sig;
    if (conditions) {
        c->conditions = sig->reqs + (sig->nreqs - conditions);
        c->nconditions = conditions;
    }
    c->assoc_types = types;
    if (g_nconf == sizeof(g_conf) / sizeof(g_conf[0])) die("too many conformances");
    return g_conf[g_nconf++] = c;
}

static void connect(void) {
    for (size_t k = 0; k < g_nconf; k++) {
        ConfConformance *c = g_conf[k];
        ConfRef *refs = NEWN(ConfRef, c->proto->nreqs);
        for (size_t i = 0; i < c->proto->nreqs; i++) {
            const RtRequirement *r = &c->proto->reqs[i];
            const RtType *t = r->subject->kind == RT_TY_PARAM ? c->type : lookup_member(c, r->subject->name);
            if (t && t->kind == RT_TY_NOMINAL) refs[i].own = lookup(t->decl, r->proto);
        }
        c->refs = refs;
    }
}

static RtDecl *nominal(RtDeclKind kind, const char *name, unsigned nparams) {
    RtDecl *d = make(kind, RT_ORIGIN_FILE, name, g_module);
    if (nparams) d->sig = signature(nparams, 0, 0, NULL);
    return d;
}

static void begin(void) {
    arena_init(&g_arena, 1u << 16);
    cg_mod_init(&g_mod, "G");
    g_module = make(RT_DECL_MODULE, RT_ORIGIN_FILE, "G", NULL);
    g_evolving = make(RT_DECL_MODULE, RT_ORIGIN_EXTERNAL, "R", NULL);
    g_fixed = make(RT_DECL_MODULE, RT_ORIGIN_EXTERNAL, "A", NULL);
    g_emit = (RtEmit){ .mod = &g_mod, .arena = &g_arena, .module = g_module, .minos = 0x000F0000, .exported = true };
}

/* Uses of tables in code. */
typedef struct {
    const RtType *type;
    const Proto *proto;
} Use;
enum { NUSE = 14, NGENERIC = 7 };
static Use g_use[NUSE], g_generic[NGENERIC];
static const RtGenericSig *g_generic_sig;

static void describe(void) {
    const RtType *self = param(0, 0), *t = param(0, 0), *u = param(0, 1);
    const RtType *integer = apply(standard("Int"), 0), *string = apply(standard("String"), 0);
    const RtDecl *array = standard("Array"), *optional = standard("Optional");
    RtDecl *printable = standard("CustomStringConvertible");
    printable->resilient = true;

    Proto *p = protocol(RT_ORIGIN_FILE, "P", g_module), *p2 = protocol(RT_ORIGIN_FILE, "P2", g_module);
    Proto *q = protocol(RT_ORIGIN_FILE, "Q", g_module), *q2 = protocol(RT_ORIGIN_FILE, "Q2", g_module);
    Proto *cb = protocol(RT_ORIGIN_FILE, "CB", g_module), *named = protocol(RT_ORIGIN_FILE, "Named", g_module);
    Proto *chain = protocol(RT_ORIGIN_FILE, "Chain", g_module), *ap = protocol(RT_ORIGIN_EXTERNAL, "AP", g_fixed);
    Proto *rbase = protocol(RT_ORIGIN_EXTERNAL, "RBase", g_evolving), *rp = protocol(RT_ORIGIN_EXTERNAL, "RP", g_evolving);
    Proto *rplain = protocol(RT_ORIGIN_EXTERNAL, "RPlain", g_evolving);
    Proto *rchain = protocol(RT_ORIGIN_EXTERNAL, "RChain", g_evolving);
    Proto *csc = NEW(Proto);
    csc->decl = printable;
    csc->p = (ConfProtocol){ .decl = printable, .members = csc->members, .evolves = true };
    property(csc, "description", string, false);

    method(p, "p", integer);
    requires(p2, self, p->decl);
    method(p2, "q", integer);
    const RtType *qa = associated(q, "A"), *qb = associated(q, "B");
    requires(q, qa, p->decl);
    method(q, "a", qa);
    requires(q2, self, q->decl);
    requires(q2, qa, p2->decl);
    requires(q2, qb, p->decl);
    cb->decl->class_bound = true;
    method(cb, "c", integer);
    requires(named, self, printable);
    method(named, "n", integer);
    method(ap, "a", integer);
    method(rbase, "rb", integer);
    const RtType *ra = associated(rp, "A");
    requires(rp, self, rbase->decl);
    requires(rp, ra, rbase->decl);
    method(rp, "f", ra);
    property(rp, "n", integer, true);
    method(rp, "d", integer);
    method(rplain, "p", integer);
    Proto *const chains[] = { chain, rchain };
    for (int i = 0; i < 2; i++) {
        const RtType *sub = associated(chains[i], "Sub");
        requires(chains[i], sub, chains[i]->decl);
        method(chains[i], "depth", integer);
        method(chains[i], "sub", sub);
    }

    RtDecl *s = nominal(RT_DECL_STRUCT, "S", 0);
    conform(s, p, NULL, 0, 0);
    conform(s, p2, NULL, 0, 0);
    RtDecl *pub = nominal(RT_DECL_STRUCT, "Pub", 0);
    pub->access = RT_ACCESS_PUBLIC;
    conform(pub, ap, NULL, 0, 0);
    conform(nominal(RT_DECL_ENUM, "E", 0), p, NULL, 0, 0);
    RtDecl *c = nominal(RT_DECL_CLASS, "C", 0);
    conform(c, p, NULL, 0, 0);
    conform(c, p2, NULL, 0, 0);
    conform(c, cb, NULL, 0, 0);
    RtDecl *gc = nominal(RT_DECL_CLASS, "GC", 1);
    conform(gc, p, NULL, 0, 0);
    conform(gc, q, NULL, 0, 2, apply(s, 0), t);
    RtDecl *d = nominal(RT_DECL_CLASS, "D", 0), *gd = nominal(RT_DECL_CLASS, "GD", 0);
    d->superclass = apply(c, 0);
    gd->superclass = apply(gc, 1, integer);
    conform(standard("NSObject"), ap, NULL, 0, 0);
    conform(standard("CGPoint"), p, NULL, 0, 0);
    conform(standard("Date"), p, NULL, 0, 0);
    const RtDecl *int_decl = standard("Int");
    conform(int_decl, p, NULL, 0, 0);
    conform(int_decl, p2, NULL, 0, 0);
    conform(int_decl, ap, NULL, 0, 0);
    RtDecl *as = make(RT_DECL_STRUCT, RT_ORIGIN_EXTERNAL, "AS", g_fixed);
    conform(as, rplain, NULL, 0, 0);
    conform(as, ap, NULL, 0, 0);
    conform(nominal(RT_DECL_STRUCT, "QS", 0), q, NULL, 0, 2, apply(s, 0), apply(array, 1, integer));
    RtDecl *qi = nominal(RT_DECL_STRUCT, "QI", 0);
    conform(qi, q, NULL, 0, 2, integer, integer);
    conform(qi, q2, NULL, 0, 0);

    RtGenericSig *t_p = NEW(RtGenericSig), *t_p2 = NEW(RtGenericSig), *t_rb = NEW(RtGenericSig);
    *t_p = SIG(1, 0, conforms(t, p->decl));
    *t_p2 = SIG(1, 0, conforms(t, p2->decl));
    *t_rb = SIG(1, 0, conforms(t, rbase->decl));
    RtDecl *box = nominal(RT_DECL_STRUCT, "Box", 1);
    conform(box, p, t_p, 1, 0);
    conform(box, p2, t_p2, 1, 0);
    const RtDecl *qb_type = nominal(RT_DECL_STRUCT, "QB", 0);
    conform(qb_type, q, NULL, 0, 2, apply(box, 1, integer), apply(box, 1, string));
    RtDecl *un = nominal(RT_DECL_STRUCT, "Un", 1);
    conform(un, p, NULL, 0, 0);
    conform(un, p2, NULL, 0, 0);
    conform(nominal(RT_DECL_STRUCT, "UA", 1), q, NULL, 0, 2, apply(s, 0), t);
    RtDecl *ub = nominal(RT_DECL_STRUCT, "UB", 1), *uc = nominal(RT_DECL_STRUCT, "UC", 1);
    ub->sig = uc->sig = *t_p;
    conform(ub, q, NULL, 0, 2, t, integer);
    conform(uc, q, NULL, 0, 2, apply(box, 1, t), apply(array, 1, t));
    RtDecl *ud = nominal(RT_DECL_STRUCT, "UD", 1);
    conform(ud, q, t_p2, 1, 2, apply(box, 1, t), t);
    conform(ud, q2, t_p2, 1, 0);
    RtDecl *ue = nominal(RT_DECL_STRUCT, "UE", 1);
    const RtDecl *sequence = standard("Sequence");
    ue->sig = SIG(1, 0, conforms(t, sequence));
    RtGenericSig *element = NEW(RtGenericSig);
    *element = SIG(1, 0, conforms(t, sequence), conforms(member(t, sequence, "Element"), p->decl));
    conform(ue, p, element, 1, 0);
    RtGenericSig *fixed = NEW(RtGenericSig), *super = NEW(RtGenericSig);
    *fixed = SIG(2, 0, { .kind = RT_REQ_SAME_TYPE, .subject = t, .type = integer }, conforms(u, p->decl));
    conform(nominal(RT_DECL_STRUCT, "UF", 2), p, fixed, 2, 0);
    *super = SIG(1, 0, { .kind = RT_REQ_SUPERCLASS, .subject = t, .type = apply(c, 0) });
    conform(nominal(RT_DECL_STRUCT, "UG", 1), p, super, 1, 0);
    conform(optional, p, t_p, 1, 0);
    conform(array, p, t_p, 1, 0);

    RtDecl *ri = nominal(RT_DECL_STRUCT, "RI", 0), *rj = nominal(RT_DECL_STRUCT, "RJ", 1);
    RtDecl *rk = nominal(RT_DECL_STRUCT, "RK", 1);
    rj->sig = *t_rb;
    conform(ri, rbase, NULL, 0, 0);
    ConfConformance *defaulted = conform(ri, rp, NULL, 0, 1, apply(ri, 0));
    conform(rj, rbase, NULL, 0, 0);
    conform(rj, rp, NULL, 0, 1, t);
    conform(rk, rbase, t_rb, 1, 0);
    conform(rk, rp, t_rb, 1, 1, apply(rk, 1, t));
    (void)defaulted;
    RtDecl *n = nominal(RT_DECL_STRUCT, "N", 0), *ng = nominal(RT_DECL_STRUCT, "NG", 1);
    conform(n, csc, NULL, 0, 0);
    conform(n, named, NULL, 0, 0);
    conform(ng, csc, NULL, 0, 0);
    conform(ng, named, NULL, 0, 0);
    RtGenericSig *t_s = NEW(RtGenericSig);
    *t_s = SIG(1, 0, { .kind = RT_REQ_SAME_TYPE, .subject = t, .type = apply(s, 0) });
    const RtDecl *uh = nominal(RT_DECL_STRUCT, "UH", 1);
    conform(uh, q, t_s, 1, 2, t, apply(array, 1, t));
    Proto *p3 = protocol(RT_ORIGIN_FILE, "P3", g_module), *q3 = protocol(RT_ORIGIN_FILE, "Q3", g_module);
    requires(p3, self, p->decl);
    requires(q3, self, q->decl);
    RtDecl *dx = nominal(RT_DECL_CLASS, "DX", 0), *gx = nominal(RT_DECL_CLASS, "GX", 0);
    RtDecl *gq = nominal(RT_DECL_CLASS, "GQ", 0), *gr = nominal(RT_DECL_CLASS, "GR", 1);
    dx->superclass = apply(c, 0);
    gx->superclass = gq->superclass = apply(gc, 1, integer);
    gr->superclass = apply(gc, 1, apply(array, 1, t));
    conform(dx, p3, NULL, 0, 0);
    conform(gx, p3, NULL, 0, 0);
    conform(gq, q3, NULL, 0, 0);
    conform(gr, q3, NULL, 0, 0);
    RtDecl *library = make(RT_DECL_MODULE, RT_ORIGIN_EXTERNAL, "Swift", NULL);
    RtDecl *main_actor = make(RT_DECL_CLASS, RT_ORIGIN_EXTERNAL, "MainActor", library);
    main_actor->mangled = "ScM";
    conform(nominal(RT_DECL_CLASS, "MA", 0), p, NULL, 0, 0)->global_actor = apply(main_actor, 0);
    conform(nominal(RT_DECL_STRUCT, "IS", 0), p, NULL, 0, 0)->global_actor = apply(nominal(RT_DECL_CLASS, "GA", 0), 0);
    RtDecl *holder = nominal(RT_DECL_STRUCT, "Holder", 1);
    RtDecl *inner = make(RT_DECL_STRUCT, RT_ORIGIN_FILE, "Inner", holder);
    inner->sig = signature(1, 1, 0, NULL);
    RtGenericSig *both = NEW(RtGenericSig);
    *both = SIG(1, 1, conforms(t, p->decl), conforms(param(1, 0), p->decl));
    conform(inner, p, both, 2, 0);

    static const char *const names[2][3] = { { "Sl", "Me", "Mg" }, { "Rl", "Re", "Rg" } };
    for (int i = 0; i < 2; i++) {
        RtDecl *sl = nominal(RT_DECL_STRUCT, names[i][0], 1), *me = nominal(RT_DECL_STRUCT, names[i][1], 0);
        RtDecl *mg = nominal(RT_DECL_STRUCT, names[i][2], 1);
        sl->sig = SIG(1, 0, conforms(t, chains[i]->decl));
        conform(sl, chains[i], NULL, 0, 1, apply(sl, 1, t));
        conform(me, chains[i], NULL, 0, 1, apply(sl, 1, apply(me, 0)));
        conform(mg, chains[i], NULL, 0, 1, apply(sl, 1, apply(mg, 1, t)));
    }
    connect();

    const RtType *box_int = apply(box, 1, integer);
    g_use[0] = (Use){ apply(s, 0), p2 };
    g_use[1] = (Use){ apply(d, 0), p };
    g_use[2] = (Use){ box_int, p2 };
    g_use[3] = (Use){ apply(box, 1, box_int), p };
    g_use[4] = (Use){ apply(n, 0), named };
    g_use[5] = (Use){ apply(ng, 1, integer), named };
    g_use[6] = (Use){ apply(gd, 0), q };
    g_use[7] = (Use){ apply(gq, 0), q3 };
    g_use[8] = (Use){ apply(array, 1, apply(optional, 1, integer)), p };
    g_use[9] = (Use){ g_conf[g_nconf - 5]->type, chain };
    g_use[10] = (Use){ apply(g_conf[g_nconf - 1]->type->decl, 1, integer), rchain };
    g_use[11] = (Use){ apply(uh, 1, apply(s, 0)), q };
    g_use[12] = (Use){ apply(qb_type, 0), q };
    g_use[13] = (Use){ apply(rk, 1, apply(rk, 1, apply(ri, 0))), rp };
    g_generic[0] = (Use){ apply(box, 1, t), p2 };
    g_generic[1] = (Use){ apply(box, 1, apply(box, 1, t)), p };
    g_generic[2] = (Use){ apply(ud, 1, t), q };
    g_generic[3] = (Use){ apply(optional, 1, t), p };
    g_generic[4] = (Use){ apply(un, 1, t), p2 };
    g_generic[5] = (Use){ box_int, p };
    g_generic[6] = (Use){ apply(uc, 1, apply(box, 1, t)), q };
    g_generic_sig = t_p2;
}

/* ---- What other files provide ----
 * Witness functions come from the reference assembly, so this test does not need conf_thunk.c. The code that yields
 * metadata and tables inside functions is a small version that covers the types above; define CONF_TEST_REAL_RT to link
 * the real one, once there is one. */

static bool emit(ConfConformance *c) {
    if (!c->symbols) {
        const char **symbols = NEWN(const char *, c->proto->nmembers);
        for (size_t i = 0; i < c->proto->nmembers; i++) symbols[i] = conf_witness_symbol(&g_emit, c, &c->proto->members[i]);
        c->symbols = symbols;
    }
    return conf_emit_conformance(&g_emit, c);
}

#ifndef CONF_TEST_REAL_RT
static void op(uint32_t insn) { me_emit_u32(&g_mod.me, g_mod.secs.text, insn); }
static void go(const char *symbol) { me_emit_bl(&g_mod.me, g_mod.secs.text, symbol); }

static bool has_table(const RtRequirement *r) {
    return r->kind == RT_REQ_CONFORMS && !r->proto->is_marker && !r->proto->is_objc;
}

static bool is_fixed(const RtGenericSig *sig, const RtType *p) {
    for (size_t i = 0; i < sig->nreqs; i++)
        if (sig->reqs[i].kind == RT_REQ_SAME_TYPE && rt_type_equal(sig->reqs[i].subject, p)) return true;
    return false;
}

/* The number of `p` among the arguments, or their total for NULL. */
static size_t argument(const RtGenericSig *sig, const RtType *p) {
    size_t n = 0;
    for (unsigned d = 0; d < sig->ndepths; d++)
        for (unsigned i = 0; i < sig->params_per_depth[d]; i++) {
            const RtType *x = param(d, i);
            if (p && rt_type_equal(x, p)) return n;
            n += !is_fixed(sig, x);
        }
    return n;
}

static void load_argument(const RtEnv *env, size_t index) {
    if (env->kind == RT_ENV_FRAME) {
        op(me_ldr_x_imm(0, env->reg, (size_t)env->offset + 8 * index));
        return;
    }
    op(me_ldr_x_imm(9, env->reg, (size_t)env->offset));
    op(me_ldr_x_imm(0, 9, 8 * ((env->decl->kind == RT_DECL_CLASS ? 10 : 2) + index)));
}

bool rt_emit_metadata(RtEmit *e, const RtType *t, const RtEnv *env, uint32_t request) {
    if (t->kind == RT_TY_PARAM) {
        if (!env || env->kind == RT_ENV_NONE || is_fixed(env->sig, t)) return rt_refuse(e, "parameter without a value");
        load_argument(env, argument(env->sig, t));
        return true;
    }
    if (t->kind == RT_TY_ASSOC) {
        op(me_sub_imm(31, 31, 16));
        if (!rt_emit_metadata(e, t->result, env, request)) return false;
        op(me_str_x_imm(0, 31, 0));
        if (!rt_emit_witness_table(e, t->result, t->proto, env)) return false;
        const char *base = rt_symbol(e, t->proto, RT_SYM_PROTOCOL_REQS_BASE);
        char name[256];
        snprintf(name, sizeof(name), "_$s%zu%s%sTl", strlen(t->name), t->name,
                 t->proto->mangled ? t->proto->mangled : "?");
        op(me_mov_x(1, 0));
        op(me_ldr_x_imm(2, 31, 0));
        cg_emit_got_load_x(&g_mod.me, g_mod.secs.text, 3, base);
        cg_emit_got_load_x(&g_mod.me, g_mod.secs.text, 4, name);
        op(me_movz_x(0, (uint16_t)request));
        go("_swift_getAssociatedTypeWitness");
        op(me_add_imm(31, 31, 16));
        return true;
    }
    if (t->kind != RT_TY_NOMINAL) return rt_refuse(e, "metadata of this type is not part of the test");
    if (!t->nargs && t->decl->origin != RT_ORIGIN_FILE) {
        cg_emit_got_load_x(&g_mod.me, g_mod.secs.text, 0, rt_symbol(e, t->decl, RT_SYM_METADATA));
        return true;
    }
    size_t n = 0;
    op(me_sub_imm(31, 31, 32));
    for (size_t i = 0; i < t->nargs; i++, n++) {
        if (!rt_emit_metadata(e, t->args[i], env, request)) return false;
        op(me_str_x_imm(0, 31, 8 * n));
    }
    for (size_t i = 0; i < t->decl->sig.nreqs; i++, n++) {
        const RtRequirement *r = &t->decl->sig.reqs[i];
        const RtType *subject = rt_type_substitute(e, r->subject, &t->decl->sig, t->args);
        if (!rt_emit_witness_table(e, subject, r->proto, env)) return false;
        op(me_str_x_imm(0, 31, 8 * n));
    }
    if (n > 3) return rt_refuse(e, "too many arguments for the test");
    for (size_t i = 0; i < n; i++) op(me_ldr_x_imm((int)i + 1, 31, 8 * i));
    op(me_movz_x(0, (uint16_t)request));
    go(rt_symbol(e, t->decl, RT_SYM_ACCESSOR));
    op(me_add_imm(31, 31, 32));
    return true;
}

bool rt_emit_witness_table(RtEmit *e, const RtType *t, const RtDecl *proto, const RtEnv *env) {
    if (t->kind == RT_TY_NOMINAL) {
        const ConfConformance *own = lookup(t->decl, proto);
        return own ? conf_emit_table(e, own, t, env) : rt_refuse(e, "%s: %s is not part of the test", t->decl->name, proto->name);
    }
    size_t index = env ? argument(env->sig, NULL) : 0;
    for (size_t i = 0; env && i < env->sig->nreqs; i++) {
        const RtRequirement *r = &env->sig->reqs[i];
        if (!has_table(r)) continue;
        if (rt_type_equal(r->subject, t)) {
            if (r->proto == proto) { load_argument(env, index); return true; }
            for (size_t k = 0; k < r->proto->ninherited; k++)
                if (r->proto->inherited[k] == proto && !r->proto->resilient) {
                    load_argument(env, index);
                    op(me_ldr_x_imm(0, 0, 8 * (k + 1)));
                    return true;
                }
        }
        index++;
    }
    return rt_refuse(e, "a table for %s is not at hand", proto->name);
}

bool rt_emit_struct(RtEmit *e, const RtDecl *d) { (void)e; (void)d; return true; }
bool rt_emit_enum(RtEmit *e, const RtDecl *d) { (void)e; (void)d; return true; }
#endif

/* A function that returns table `x<index_reg>` of a list. Its frame has the arguments of `sig`, if any. */
static void emit_uses(const char *symbol, int index_reg, const Use *uses, size_t n, const RtGenericSig *sig) {
    MeBuilder *m = &g_mod.me;
    int text = g_mod.secs.text;
    const RtEnv env = { .sig = sig, .kind = RT_ENV_FRAME, .reg = 28, .offset = 0 };
    size_t *done = NEWN(size_t, n);
    me_def_here(m, symbol, text, true, false, false);
    me_emit_u32(m, text, 0xA9BE4FFCu);              /* stp x28, x19, [sp, #-32]! */
    me_emit_u32(m, text, 0xA9017BFDu);              /* stp x29, x30, [sp, #16] */
    me_emit_u32(m, text, me_add_imm(29, 31, 16));
    me_emit_u32(m, text, me_sub_imm(31, 31, 16));
    me_emit_u32(m, text, me_add_imm(28, 31, 0));
    me_emit_u32(m, text, me_str_x_imm(3, 28, 0));
    me_emit_u32(m, text, me_str_x_imm(4, 28, 8));
    me_emit_u32(m, text, me_mov_x(19, index_reg));
    for (size_t i = 0; i < n; i++) {
        size_t skip = me_emit_cbnz_x_ph(m, text, 19);
        const ConfConformance *c = lookup(uses[i].type->decl, uses[i].proto->decl);
        if (!c || !conf_emit_table(&g_emit, c, uses[i].type, sig ? &env : NULL)) die("table refused");
        done[i] = me_emit_b_ph(m, text);
        me_patch_cb(m, text, skip, m->secs[text].len);
        me_emit_u32(m, text, me_sub_imm(19, 19, 1));
    }
    me_emit_u32(m, text, me_movz_x(0, 0));
    for (size_t i = 0; i < n; i++) me_patch_b(m, text, done[i], m->secs[text].len);
    me_emit_u32(m, text, me_sub_imm(31, 29, 16));
    me_emit_u32(m, text, 0xA9417BFDu);              /* ldp x29, x30, [sp, #16] */
    me_emit_u32(m, text, 0xA8C24FFCu);              /* ldp x28, x19, [sp], #32 */
    me_emit_u32(m, text, 0xD65F03C0u);              /* ret */
}

/* ---- The assembly ---- */

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die(path);
    size_t n = 0, cap = 1u << 20;
    char *text = (char *)malloc(cap + 1);
    for (size_t got; text && (got = fread(text + n, 1, cap - n, f)) > 0;) {
        n += got;
        if (n == cap) text = (char *)realloc(text, (cap *= 2) + 1);
    }
    fclose(f);
    if (!text) die("out of memory");
    text[n] = '\0';
    return text;
}

static bool starts(const char *s, const char *with) { return strncmp(s, with, strlen(with)) == 0; }

/* The symbol at `s`, with or without quotes. */
static const char *symbol_at(const char *s, const char **end) {
    static char name[8192];
    size_t n = 0;
    bool quoted = *s == '"';
    if (quoted) s++;
    while (*s && *s != '\n' && n + 1 < sizeof(name) &&
           (quoted ? *s != '"' : *s != ':' && *s != ' ' && *s != ',' && *s != '\t' && *s != '+' && *s != ')'))
        name[n++] = *s++;
    name[n] = '\0';
    if (quoted && *s == '"') s++;
    if (end) *end = s;
    return name;
}

static MeSym *ours(const char *name) {
    int i = me_find_sym(&g_mod.me, name);
    return i < 0 ? NULL : &g_mod.me.syms[i];
}

static bool is_replaced(const char *name) {
    const MeSym *s = ours(name);
    size_t n = strlen(name);
    return s && s->sec_idx >= 0 && ((s->is_ext && !s->is_weak_def) || (n > 2 && strcmp(name + n - 2, "Hc") == 0));
}

static bool has_relocation(const MeSec *s, uint32_t at) {
    for (size_t i = 0; i < s->nrels; i++)
        if ((uint32_t)s->rels[i].r_address == at) return true;
    return false;
}

static int g_errors;

/* Compare one data directive of the reference with the bytes of ours. Returns its size. */
static uint32_t compare_directive(const char *line, const char *name, const MeSec *s, uint32_t at) {
    static const struct { const char *name; uint32_t size; } sizes[] = {
        { ".long", 4 }, { ".quad", 8 }, { ".short", 2 }, { ".byte", 1 } };
    while (*line == ' ' || *line == '\t') line++;
    if (starts(line, ".space")) return (uint32_t)strtoul(line + 6, NULL, 0);
    for (size_t i = 0; i < 4; i++) {
        if (!starts(line, sizes[i].name)) continue;
        uint32_t size = sizes[i].size;
        const char *value = line + strlen(sizes[i].name);
        char *end;
        long long number = strtoll(value, &end, 0);
        bool constant = end != value && (*end == '\n' || *end == '\0' || *end == ' ' || *end == '\t' || *end == ';');
        uint64_t word = 0;
        if (at + size > s->len) { printf("%s: ours is shorter\n", name); g_errors++; return size; }
        memcpy(&word, s->data + at, size);
        bool refers = has_relocation(s, at);
        uint64_t mask = size == 8 ? ~0ull : (1ull << (8 * size)) - 1;
        if (constant ? refers || word != ((uint64_t)number & mask) : !refers) {
            printf("%s+%u: ours %s0x%llx, reference %.60s\n", name, at, refers ? "reference " : "",
                   (unsigned long long)word, line);
            g_errors++;
        }
        return size;
    }
    return 0;
}

static bool ends_block(const char *line) {
    static const char *const ends[] = { ".globl", ".section", ".private_extern", ".p2align", ".weak", ".zerofill",
                                        ".no_dead_strip", ".text", ".subsections", ".set" };
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '"' || *line == '_' || *line == 'l') return true;
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++)
        if (starts(line, ends[i])) return true;
    return false;
}

static void replace_definitions(const char *in, const char *out) {
    char *text = read_file(in);
    FILE *f = fopen(out, "wb");
    if (!f) die(out);
    size_t nsyms = g_mod.me.nsyms, dropped = 0;
    bool *found = (bool *)calloc(nsyms + 1, sizeof(bool));
    if (!found) die("out of memory");
    /* What ours refers to becomes visible to it. */
    for (char *line = text; *line;) {
        char *next = strchr(line, '\n');
        const char *end;
        if (*line == '"' || *line == '_') {
            const char *name = symbol_at(line, &end);
            const MeSym *s = ours(name);
            if (s && (*end == ':' || starts(end, " = "))) {
                found[s - g_mod.me.syms] = true;
                if (s->sec_idx < 0) fprintf(f, "\t.globl\t\"%s\"\n", name);
            }
        }
        if (!next) break;
        line = next + 1;
    }
    char block[8192] = "";
    const MeSec *section = NULL;
    uint32_t base = 0, at = 0;
    for (char *line = text; *line;) {
        char *next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) + 1 : strlen(line);
        const char *end, *word = line;
        while (*word == ' ' || *word == '\t') word++;
        bool drop = false;
        if (block[0] && ends_block(line)) block[0] = '\0';
        if (*line == '"' || *line == '_' || *line == 'l') {
            const char *name = symbol_at(line, &end);
            if (*end == ':' && is_replaced(name)) {
                const MeSym *s = ours(name);
                snprintf(block, sizeof(block), "%s", name);
                section = &g_mod.me.secs[s->sec_idx];
                base = (uint32_t)s->sec_off;
                at = base;
                dropped++;
                drop = true;
            }
        } else if (starts(word, ".globl") || starts(word, ".private_extern") || starts(word, ".weak") ||
                   starts(word, ".no_dead_strip")) {
            const char *name = word + strcspn(word, " \t");
            name += strspn(name, " \t");
            drop = is_replaced(symbol_at(name, NULL));
        } else if (block[0]) {
            at += compare_directive(line, block, section, at);
            drop = true;
        }
        if (!drop) fwrite(line, 1, len, f);
        line += len;
    }
    fclose(f);
    for (size_t i = 0; i < nsyms; i++) {
        const MeSym *s = &g_mod.me.syms[i];
        if (found[i] || s->is_weak_def || (s->sec_idx >= 0 && !s->is_ext)) continue;
        const char *module = strstr(s->name, "1G");
        if (s->sec_idx < 0 && (!module || starts(module, "1Global"))) continue;     /* from a library */
        if (starts(s->name, "_conf_test_")) continue;
        printf("not in the reference: %s\n", s->name);
        g_errors++;
    }
    printf("replaced %zu definitions, %d differences\n", dropped, g_errors);
    free(found);
    free(text);
}

/* ---- Refusals and limits ---- */

static int g_checks;

static void expect(bool ok, const char *what) {
    g_checks++;
    if (ok) return;
    printf("FAIL %s%s%s\n", what, g_emit.error ? ": " : "", g_emit.error ? g_emit.error : "");
    g_errors++;
}

static void restart(void) {
    cg_mod_free(&g_mod);
    arena_free(&g_arena);
    g_nconf = 0;
    begin();
}

static void expect_refusal(ConfConformance *c, const char *why) {
    bool ok = emit(c);
    expect(!ok && g_emit.error && strstr(g_emit.error, why), why);
}

/* Int: P, where P inherits a protocol of another module and the table of Int for that is as `ref` says. */
static ConfConformance *told_base(int table, const char *symbol) {
    restart();
    RtDecl *base = standard("CustomStringConvertible");
    base->resilient = true;
    Proto *p = protocol(RT_ORIGIN_FILE, "P", g_module);
    requires(p, param(0, 0), base);
    ConfRef *ref = NEWN(ConfRef, p->p.nreqs);
    if (table == CONF_TABLE_CONSTANT) ref->table = CONF_TABLE_CONSTANT;
    if (table == CONF_TABLE_DEPENDENT) ref->table = CONF_TABLE_DEPENDENT;
    ref->symbol = symbol;
    ConfConformance *c = conform(standard("Int"), p, NULL, 0, 0);
    c->refs = ref;
    return c;
}

static void check_refusals(void) {
    const RtType *self;
    Proto *p, *q;
    ConfConformance *c;

    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    c = conform(nominal(RT_DECL_STRUCT, "S", 0), p, NULL, 0, 0);
    RtType any = { .kind = RT_TY_EXISTENTIAL };
    c->type = &any;
    expect_refusal(c, "other than a struct");

    restart();
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    method(p, "p", apply(standard("Int"), 0));
    c = conform(nominal(RT_DECL_STRUCT, "S", 0), p, NULL, 0, 0);
    c->symbols = NEWN(const char *, 1);
    expect_refusal(c, "lacks a member");

    /* a conformance of another module: the caller says what its table is */
    c = told_base(CONF_TABLE_CONSTANT, NULL);
    expect_refusal(c, "without a symbol");
    c = told_base(CONF_TABLE_CONSTANT, "_$sSis23CustomStringConvertiblesWP");
    expect(emit(c) && conf_static_table(&g_emit, c), "a base table that is said to be constant");
    c = told_base(CONF_TABLE_DEPENDENT, NULL);
    expect(!conf_static_table(&g_emit, c) && !g_emit.error, "a base table that is said to be made at run time");

    /* a conformance of another module that has no description: constant or not is unknown */
    restart();
    RtDecl *printable = standard("CustomStringConvertible");
    printable->resilient = true;
    self = param(0, 0);
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    requires(p, self, printable);
    expect_refusal(conform(standard("Int"), p, NULL, 0, 0), "cannot tell");

    /* a type of its own in another file: the conformance to a protocol of another module is never constant */
    restart();
    printable = standard("CustomStringConvertible");
    printable->resilient = true;
    self = param(0, 0);
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    requires(p, self, printable);
    c = conform(nominal(RT_DECL_STRUCT, "S", 0), p, NULL, 0, 0);
    expect(conf_static_table(&g_emit, c) == NULL && !g_emit.error, "dependent base without a description");

    restart();
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    q = protocol(RT_ORIGIN_FILE, "Q", g_module);
    requires(q, associated(q, "A"), p->decl);
    c = conform(nominal(RT_DECL_STRUCT, "S", 0), q, NULL, 0, 1, NULL);
    expect_refusal(c, "associated type A");

    restart();
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    RtGenericSig many = { 0 };
    unsigned count = 300;
    RtRequirement *reqs = NEWN(RtRequirement, count);
    for (unsigned i = 0; i < count; i++) reqs[i] = conforms(param(0, i), p->decl);
    many = (RtGenericSig){ &count, 1, reqs, count, NULL };
    RtDecl *wide = nominal(RT_DECL_STRUCT, "Wide", count);
    expect_refusal(conform(wide, p, &many, count, 0), "too many conditions");

    /* names and tables have no limits of their own */
    restart();
    char *name = (char *)NEWN(char, 5000);
    memset(name, 'n', 4999);
    p = protocol(RT_ORIGIN_FILE, name, g_module);
    c = conform(nominal(RT_DECL_STRUCT, name, 0), p, NULL, 0, 0);
    size_t bases = 600;
    RtRequirement *up = NEWN(RtRequirement, bases);
    ConfRef *refs = NEWN(ConfRef, bases);
    self = param(0, 0);
    const RtDecl *type = c->type->decl;
    for (size_t i = 0; i < bases; i++) {
        char *each = (char *)NEWN(char, 16);
        snprintf(each, 16, "B%zu", i);
        Proto *b = protocol(RT_ORIGIN_FILE, each, g_module);
        up[i] = conforms(self, b->decl);
        ConfConformance *own = NEW(ConfConformance);
        *own = *c;
        own->proto = &b->p;
        own->type = apply(type, 0);
        refs[i].own = own;
    }
    p->p.reqs = up;
    p->p.nreqs = bases;
    c->refs = refs;
    expect(emit(c), "long names and 600 inherited protocols");
    size_t before = g_mod.me.secs[g_mod.secs.constg_swiftt].len;
    expect(emit(c) && g_mod.me.secs[g_mod.secs.constg_swiftt].len == before, "twice is once");
    const char *table = conf_static_table(&g_emit, c);
    const MeSym *s = table ? ours(table) : NULL;
    expect(s && s->sec_idx == g_mod.secs.data_const, "constant table without references is read-only");

    /* a private type gives local symbols */
    restart();
    p = protocol(RT_ORIGIN_FILE, "P", g_module);
    RtDecl *hidden = nominal(RT_DECL_STRUCT, "Hidden", 0);
    hidden->access = RT_ACCESS_PRIVATE;
    hidden->discriminator = "_0123456789ABCDEF0123456789ABCDEF";
    c = conform(hidden, p, NULL, 0, 0);
    expect(emit(c), "private type");
    s = ours(conf_descriptor_symbol(&g_emit, c, NULL));
    expect(s && s->sec_idx >= 0 && !s->is_ext, "private descriptor is local");
}

/* ---- Commands ---- */

static void write_file(const char *dir, const char *name, const char *text) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(text, 1, strlen(text), f) != strlen(text) || fclose(f)) die(path);
}

int main(int argc, char **argv) {
    begin();
    if (argc == 3 && strcmp(argv[1], "src") == 0) {
        write_file(argv[2], "R.swift", k_evolving);
        write_file(argv[2], "A.swift", k_fixed);
        write_file(argv[2], "types.swift", k_types);
        write_file(argv[2], "more.swift", k_more);
        write_file(argv[2], "uses.swift", k_uses);
        write_file(argv[2], "main.swift", k_main);
        write_file(argv[2], "expected.c", k_expected);
        write_file(argv[2], "run.sh", k_run);
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "obj") == 0) {
        describe();
        for (size_t i = 0; i < g_nconf; i++)
            if (!emit(g_conf[i])) die("refused");
        emit_uses("_conf_test_table", 0, g_use, NUSE, NULL);
        emit_uses("_conf_test_generic", 1, g_generic, NGENERIC, g_generic_sig);
        printf("%zu conformances\n", g_nconf);
        replace_definitions(argv[2], argv[3]);
        if (!me_write_obj(&g_mod.me, argv[4], g_emit.minos, 0x001A0000)) die("cannot write the object");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "refuse") == 0) {
        check_refusals();
        printf("%d checks, %d failed\n", g_checks, g_errors);
        return g_errors != 0;
    }
    fprintf(stderr, "usage: %s src <dir> | obj <in.s> <out.s> <out.o> | refuse\n", argv[0]);
    return 2;
}
