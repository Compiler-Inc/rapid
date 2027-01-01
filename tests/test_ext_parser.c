/*
 * test_ext_parser.c: syntax acceptance and rejection tests for the lexer and parser.
 *
 *   1. valid sources must parse without errors
 *   2. invalid sources must report at least one error, with a message
 *   3. selected sources must produce the tree that later stages rely on
 *   4. every source, cut short at every byte, must parse without reading outside its buffer
 *
 * Build:
 *   clang -std=c11 -g -O1 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -Icompiler -o /tmp/test_ext_parser tests/test_ext_parser.c \
 *     compiler/parser.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/arena.c
 */
#include "../compiler/lexer.h"
#include "../compiler/parser.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Case {
    const char *group;
    const char *src;
} Case;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const Case valid_cases[] = {
    /* numbers */
    {"numbers", "let a = 0x1F"},
    {"numbers", "let a = 0x1.8p3"},
    {"numbers", "let a = 1_000.5e-3"},
    {"numbers", "let a = 0b1010 + 0o17"},
    {"numbers", "let a = 0x1FFF.eap"},
    {"numbers", "let a = 1.description"},
    /* strings */
    {"strings", "let a = \"tab\\t nul\\0 quote\\\" \\u{1F600}\""},
    {"strings", "let a = \"\"\"\n  one\n    two \\\n  three\n  \"\"\""},
    {"strings", "let a = #\"raw \\n \\#(x)\"#"},
    {"strings", "let a = \"\\(x, y) \\(b ? \"p\" : \"q\")\""},
    {"strings", "let a = \"\\()\""},
    /* names */
    {"names", "let `class` = 1"},
    {"names", "let `odd name` = 1"},
    {"names", "let été = 1"},
    {"names", "let get = 1, set = 2, open = 3, some = 4"},
    {"names", "f(in: 1, class: 2, for: 3)"},
    {"names", "let copy = 1\nlet y = copy\nlet z = 2"},
    {"names", "let unsafe = 1\nlet b = unsafe\nreturn"},
    {"names", "ForEach($rows) { $row in row }"},
    {"names", "f { ($a, b) in a }"},
    /* separators */
    {"separators", "let a = 1; let b = 2"},
    {"separators", "f(); g()"},
    {"separators", "struct S { var a = 1; var b = 2 }"},
    {"separators", "f(1, 2,)"},
    {"separators", "let a = [1, 2,]"},
    /* operators */
    {"operators", "let a = b + c"},
    {"operators", "let a = b+c"},
    {"operators", "let a = -b * !c"},
    {"operators", "let a = b... , c = ..<d"},
    {"operators", "let a = b ? c : d"},
    {"operators", "let a = f(x) ?.b : .c"},
    {"operators", "let a = x?.y!.z"},
    {"operators", "let a = b ?\? c"},
    {"operators", "let r = xs.reduce(0, +)"},
    /* functions */
    {"functions", "func f(_ a: Int, b c: String = \"\") async throws -> Int { 1 }"},
    {"functions", "func f() throws(E) {}"},
    {"functions", "func f(a: inout Int, b: borrowing T, c: consuming T, d: sending U) {}"},
    {"functions", "func f(_ x: _const Int) {}"},
    {"functions", "func f(_ x: @escaping() -> Void) {}"},
    {"functions", "func f(_ xs: Int...) {}"},
    {"functions", "prefix func - (a: A) -> A { a }"},
    {"functions", "func + (a: A, b: A) -> A { a }"},
    /* types */
    {"types", "let f: (Int, _ b: String) async throws -> Void"},
    {"types", "let t: (a: Int, b: String)"},
    {"types", "let p: any P & Q"},
    {"types", "func f(_ x: some P) -> some Q { x }"},
    {"types", "let a: [String: [Int]]? = nil"},
    {"types", "let a: [3 of Int]"},
    {"types", "let m: Foo.Type, n: P.Protocol"},
    {"types", "let x: Swift::Int = 1"},
    {"types", "let x: Foundation::NSNotification.Foundation::Name"},
    {"types", "let f: @Sendable (Int) -> Void"},
    {"types", "let d = [String: () -> Int]()"},
    {"types", "struct S<T>: ~Copyable where T: ~Copyable {}"},
    /* generics */
    {"generics", "func f<T: P, each U>(_ t: T, _ u: repeat each U) where T.A == Int, T: Q {}"},
    {"generics", "func f<each T>(_ t: repeat [each T]) {}"},
    {"generics", "struct S<let N: Int> {}"},
    {"generics", "let a = G<Int, [String]>()"},
    {"generics", "let a = b < c"},
    {"generics", "protocol P<A> { associatedtype A: Q = Int where A: R }"},
    /* modifiers */
    {"modifiers", "public private(set) var a = 1"},
    {"modifiers", "class C { public final override class func f() {} }"},
    {"modifiers", "struct S { static let a = 1 }"},
    {"modifiers", "class C { unowned(unsafe) var a: C; weak var b: C? }"},
    {"modifiers", "nonisolated(unsafe) var a = 1"},
    /* placement */
    {"placement", "struct S { init() {}; subscript(i: Int) -> Int { i } }"},
    {"placement", "class C { deinit {} }"},
    {"placement", "enum E { case a, b(Int), c(x: Int, _: String) }"},
    {"placement", "enum E: Int { case a = 1, b = -2 }"},
    {"placement", "extension A { func f() {} }"},
    /* inheritance */
    {"inheritance", "protocol P: class {}"},
    {"inheritance", "class C: B, P {}"},
    /* properties */
    {"properties", "struct S { var a: Int { 1 } }"},
    {"properties", "struct S { var a: Int { get { 1 } set { } } }"},
    {"properties", "struct S { var a: Int { get async throws { 1 } } }"},
    {"properties", "struct S { var a = 1 { willSet { } didSet(old) { } } }"},
    {"properties", "protocol P { var a: Int { get set } }"},
    {"properties", "protocol P { var a: Int { mutating get async } }"},
    {"properties", "struct S { var a: Int { _read { yield b } _modify { yield &b } } }"},
    {"properties", "let (a, b) = (1, 2)"},
    /* protocols */
    {"protocols", "protocol P { func f(); init(); static func + (a: Self, b: Self) -> Self }"},
    /* operator declarations */
    {"operator declarations", "infix operator +++: AdditionPrecedence"},
    {"operator declarations", "prefix operator ++"},
    {"operator declarations", "precedencegroup A { associativity: left higherThan: B lowerThan: C, D assignment: true }"},
    /* type aliases */
    {"type aliases", "typealias A = Int"},
    {"type aliases", "typealias A<T> = [T] where T: P"},
    /* patterns */
    {"patterns", "if case .some(let x) = y {}"},
    {"patterns", "switch x { case let (a, b) where a > b: f(); default: break }"},
    {"patterns", "switch x { case is Int: f(); case let y as String: g(y); case .a, .b: h(); case 1...3: i(); default: break }"},
    {"patterns", "switch x { case (1 << 63) - 1: f(); default: break }"},
    {"patterns", "switch x { case let a?\?: f(); default: break }"},
    {"patterns", "do { try f() } catch Tree<A.Type>.error(let x) { g(x) }"},
    {"patterns", "if case .a(.b((let q))) = x {}"},
    {"patterns", "for (i, x) in xs.enumerated() where i > 0 {}"},
    /* statements */
    {"statements", "if let a, let b = c, a > b {} else if #available(iOS 15, *) {} else {}"},
    {"statements", "guard let a else { fatalError() }"},
    {"statements", "outer: while true { continue outer }"},
    {"statements", "repeat { f() } while x"},
    {"statements", "for await x in xs {}"},
    {"statements", "for try await x in xs {}"},
    {"statements", "do { try f() } catch let e as E { g(e) } catch { h() }"},
    {"statements", "defer { f() }"},
    {"statements", "let a = if x { 1 } else { 2 }"},
    {"statements", "let a = switch x { case 1: \"a\"; default: \"b\" }"},
    /* closures */
    {"closures", "f { a, b in a + b }"},
    {"closures", "f { (a: Int, b: Int) async throws -> Int in a }"},
    {"closures", "f { [weak self, x, y = z] in x }"},
    {"closures", "f { @MainActor [x] a in a }"},
    {"closures", "f { $0 + $1 }"},
    {"closures", "f(1) { $0 } label: { $0 }"},
    {"closures", "f { a in { $0 } }"},
    /* key paths */
    {"key paths", "let a = \\A.b.c"},
    {"key paths", "let a = \\.b?.c"},
    {"key paths", "let a = \\A.[0].b"},
    {"key paths", "let a = \\.self"},
    {"key paths", "let a = #selector(getter: A.b)"},
    {"key paths", "let a = #keyPath(A.b)"},
    /* attributes */
    {"attributes", "@available(iOS 15, macOS 12.0, *) func f() {}"},
    {"attributes", "@available(*, deprecated, message: \"no\", renamed: \"g\") func f() {}"},
    {"attributes", "@available(swift 5.0) func f() {}"},
    {"attributes", "@inline(__always) func f() {}"},
    {"attributes", "@inline(never) func f() {}"},
    {"attributes", "@objc(foo:bar:) func f(a: Int, b: Int) {}"},
    {"attributes", "class C { @objc func f() {} }"},
    {"attributes", "@Swift::MainActor func f() {}"},
    {"attributes", "switch x { case 1: f(); @unknown default: g() }"},
    /* conditions */
    {"conditions", "#if os(macOS) && !DEBUG || canImport(Foo, _version: 1.2)\nlet a = 1\n#elseif swift(>=5.5) && compiler(<9)\nlet a = 2\n#else\nlet a = 3\n#endif"},
    {"conditions", "#if compiler(>=99)\nsome future syntax ~~ here\n#endif"},
    {"conditions", "struct S {\n#if DEBUG\n  var a = 1\n#endif\n}"},
    {"conditions", "let a = b\n#if DEBUG\n  .c()\n#else\n  .d { $0 }\n#endif"},
    {"conditions", "switch x {\n#if DEBUG\ncase 1: f()\n#endif\ndefault: g()\n}"},
    {"conditions", "#if DEBUG\n@available(iOS 15, *)\n#endif\nfunc f() {}"},
    /* directives */
    {"directives", "#sourceLocation(file: \"a.swift\", line: 1)\nlet a = 1\n#sourceLocation()"},
    {"directives", "let a = #file, b = #line, c = #function"},
    {"directives", "#warning(\"careful\")"},
    {"directives", "if #available(iOS 15, macOS 12, *) {}"},
    {"directives", "guard #unavailable(iOS 15) else { fatalError() }"},
    /* accessors */
    {"accessors", "struct S { var x: Int { get { 1 } set(v) { } } }"},
    {"accessors", "var x = 1 { willSet(new) { } didSet(old) { } }"},
    {"accessors", "var x = 1 { didSet(`in`) { } }"},
    {"accessors", "struct S { var x: Int { init(v) { } get { 1 } } }"},
    {"accessors", "var x = foo { get }"},
    {"accessors", "var x: Foo = .init { get }"},
    {"accessors", "var x = foo { set(1) }"},
    {"accessors", "var x: Int = foo { get { 1 } }"},
    {"accessors", "var x = foo { _read(x) }"},
    {"accessors", "let d = lock.withLock { get() }"},
    {"accessors", "let d = foo { get(x).bar }, e = foo { borrow { 1 } }"},
    {"accessors", "struct S { lazy var d = foo { get() } }"},
    {"accessors", "var x = foo() { @a willSet { } didSet { } }"},
    {"accessors", "var x = foo { didSetup() }"},
    {"accessors", "var x = foo { a in didSet { } }"},
    {"accessors", "struct S { var x: Int = foo() { @storageRestrictions(initializes: y) init(v) { } get { 1 } } }"},
    {"accessors", "struct S { var x: Int { borrow { return y } mutate { return &y } } ; var y: Int }"},
    {"accessors", "struct S { var x: Int { mutate { &y } borrow { y } } }"},
    {"accessors", "struct S { var x: Int { @inlinable mutating borrow { y } @inlinable nonmutating mutate { &y } } }"},
    {"accessors", "struct S { subscript(i: Int) -> Int { borrow { y } mutate { &y } } }"},
    {"accessors", "protocol P { var x: Int { borrow mutate } }"},
    {"accessors", "protocol P { subscript(i: Int) -> Int { borrow } }"},
    {"accessors", "var x: Int { getter.x }"},
    {"accessors", "var x: Int { `get`.x }"},
    {"accessors", "var x: Int { borrowed }"},
    {"accessors", "var x: Int { setUp { 1 } }"},
    {"accessors", "var x: Int { mutating + 1 }"},
    {"accessors", "var x: Int { dynamic\nget }"},
    {"accessors", "var x: Int { mutating get { 1 } nonmutating set { } }"},
    {"accessors", "var x: Int { __consuming get { 1 } }"},
    {"accessors", "var x: Int { get { 1 } set { } _modify { } }"},
    {"accessors", "protocol P { var x: Int { } }"},
    {"accessors", "extension P { subscript(i: Int) -> Int { } }"},
    /* modifier look-ahead */
    {"modifier look-ahead", "class C { class package func f() {} }"},
    {"modifier look-ahead", "class C { class open func f() {} }"},
    {"modifier look-ahead", "class C { class weak var x: C? { nil } }"},
    {"modifier look-ahead", "class C { class distributed func f() {} }"},
    {"modifier look-ahead", "class C { class mutating func f() {} }"},
    {"modifier look-ahead", "class C { class lazy var x: Int { 1 } }"},
    {"modifier look-ahead", "class C { class unowned(safe) var x: C { y } }"},
    {"modifier look-ahead", "class C { class prefix func +++(a: C) {} }"},
    {"modifier look-ahead", "class C { class nonmutating\n  func f() {} }"},
    {"modifier look-ahead", "class C { class isolated func f() {} }"},
    {"modifier look-ahead", "class final: Foo {}"},
    {"modifier look-ahead", "class dynamic: Foo {}"},
    {"modifier look-ahead", "class nonisolated\n{}"},
    {"modifier look-ahead", "class override: Foo {}"},
    {"modifier look-ahead", "class final<T> {}"},
    {"modifier look-ahead", "class lazy where T: U {}"},
    {"modifier look-ahead", "public class final: Foo {}"},
    {"modifier look-ahead", "func f() { class final {} }"},
    {"modifier look-ahead", "class C { class final: D {} }"},
    {"modifier look-ahead", "class C { private (set) var x = 1 }"},
    {"modifier look-ahead", "public (set) var x = 1"},
    {"modifier look-ahead", "class C { public private ( set ) var x = 1 }"},
    {"modifier look-ahead", "class C { unowned (safe) var y: C }"},
    {"modifier look-ahead", "nonisolated (unsafe) var z = 1"},
    {"modifier look-ahead", "class C { open(set) var x = 1 }"},
    {"modifier look-ahead", "class C { open (set) var x = 1 }"},
    {"modifier look-ahead", "open(set)\nvar x = 1"},
    {"modifier look-ahead", "@foo open(set) var x = 1"},
    {"modifier look-ahead", "package(set) var x = 1"},
    {"modifier look-ahead", "_const let x = 1"},
    {"modifier look-ahead", "class C { _const let x = 1 }"},
    {"modifier look-ahead", "struct S { static _const let x = 1 }"},
    {"modifier look-ahead", "struct S { _const static let x = 1 }"},
    {"modifier look-ahead", "_const func f() {}"},
    {"modifier look-ahead", "func f() { _local let y = self }"},
    {"modifier look-ahead", "func f() { _local var y = 1 }"},
    {"modifier look-ahead", "_local func f() {}"},
    {"modifier look-ahead", "class C { _const\n  var x: Int }"},
    {"modifier look-ahead", "_const"},
    {"modifier look-ahead", "_const = 1"},
    {"modifier look-ahead", "_const\nlet x = 1"},
    {"modifier look-ahead", "_local(1)\nlet x = 1"},
    {"modifier look-ahead", "public _const let x = 1"},
    {"modifier look-ahead", "class _const {}"},
    {"modifier look-ahead", "return\n_const let x = 1"},
    {"modifier look-ahead", "class C { isolated public deinit {} }"},
    {"modifier look-ahead", "class C { isolated subscript(i: Int) -> Int { 1 } }"},
    {"modifier look-ahead", "isolated let x = 1"},
    {"modifier look-ahead", "class C { isolated nonisolated func f() {} }"},
    {"modifier look-ahead", "isolated class C {}"},
    {"modifier look-ahead", "isolated"},
    {"modifier look-ahead", "isolated = 1"},
    {"modifier look-ahead", "isolated\nlet x = 1"},
    {"modifier look-ahead", "isolated\nactor.foo()"},
    {"modifier look-ahead", "final\nmacro = 1"},
    {"modifier look-ahead", "let c = { [weak isolated] in 1 }"},
    {"modifier look-ahead", "unsafe\nlet x = 1"},
    {"modifier look-ahead", "unsafe foo()"},
    {"modifier look-ahead", "class C { __consuming func f() {} }"},
    {"modifier look-ahead", "__borrowing\nlet x = 1"},
    {"modifier look-ahead", "sending\nfunc f() {}"},
    {"modifier look-ahead", "private var x = 1"},
    {"modifier look-ahead", "#if A\nprivate var x = 1\n#endif"},
    {"modifier look-ahead", "func f() { struct S { private var x = 1 } }"},
    {"modifier look-ahead", "let c = { class S { public func g() {} } }"},
    {"modifier look-ahead", "func f() { struct S {\n#if A\nprivate var x = 1\n#endif\n} }"},
    {"modifier look-ahead", "func f() { final class A {} }"},
    {"modifier look-ahead", "do { }\npublic func f() {}"},
    {"modifier look-ahead", "infix operator +++"},
    {"modifier look-ahead", "prefix postfix var x = 1"},
    {"modifier look-ahead", "prefix func +++(a: Int) {}"},
    /* declarations */
    {"declarations", "func f(in: Int, for x: Int, _ in: Int, _ `inout`: Int, _: Int) {}"},
    {"declarations", "func f(isolated a b: Int, __owned c: Int, _const d: Int) {}"},
    {"declarations", "func f(@Foo a: Int, a: @escaping () -> Void) {}"},
    {"declarations", "struct S { subscript(a: Int = 1) -> Int { 1 } ; init(a: Int = 1) {} }"},
    {"declarations", "protocol P { func f(x: Int); struct S { func f(x: Int = 1) {} } }"},
    {"declarations", "protocol P { macro m(x: Int = 1) = #foo }"},
    {"declarations", "extension P { func f(x: Int = 1) {} }"},
    {"declarations", "protocol P<T, U>: Q where T: R { }"},
    {"declarations", "protocol P<each, self, Self, `class`> { }"},
    {"declarations", "protocol P { associatedtype `each`: Q; associatedtype some }"},
    {"declarations", "struct S<self: Q, each T: ~Copyable, U: Any & Q, V: some Q> {}"},
    {"declarations", "func ?<T>(a: T, b: T) {}"},
    {"declarations", "func ?\?(a: S, b: S) {} ; func ->>(a: S, b: S) {} ; func ...(a: S, b: S) {} ; func ==(a: S, b: S) {}"},
    {"declarations", "infix operator -> ; infix operator .+ : `class` ; infix operator ="},
    {"declarations", "import class Foundation.NSObject ; import func A.f ; import A.`self` ; import some ; import $a"},
    {"declarations", "import A\n.foo()"},
    {"declarations", "macro m()\nmacro m<T>(a: T) -> Int = #foo"},
    {"declarations", "func f(macro: Int, actor: A) { macro as Any ; if macro is Int {} ; actor as Any }"},
    {"declarations", "enum E { case a(@escaping () -> Void), b(x: @escaping () -> Void), c(@Foo Int), d(`inout`: Int, in: Int), e(_ _: Int) }"},
    {"declarations", "func f<T>() where 5 == T {}"},
    {"declarations", "struct S<T, U>: Q where -5 == T, U == - 5, T == 0x5 {}"},
    {"declarations", "extension S { func f() where 5: N {} }"},
    {"declarations", "let x: required ; let y: [override] ; let z: Foo.required?"},
    {"declarations", "extension required {}"},
    {"declarations", "class C { var x: Int\n required init() {}\n func f() -> Foo\n override func g() {} }"},
    {"declarations", "precedencegroup Self { `associativity`: `left` higherThan: B, $c, `class` }"},
    /* attribute arguments */
    {"attribute arguments", "let x: @autoclosure() -> Int"},
    {"attribute arguments", "func f(_ a: @autoclosure @MainActor() -> Void) {}"},
    {"attribute arguments", "let x: @concurrent() async -> Void"},
    {"attribute arguments", "let x: @MainActor(Int) throws(E) -> Void"},
    {"attribute arguments", "let x: @Foo(1) () -> Void"},
    {"attribute arguments", "let x: @unchecked(Int) -> Void"},
    {"attribute arguments", "let x = { @concurrent(x) in 1 }"},
    {"attribute arguments", "@discardableResult func f() -> Int { 1 }"},
    {"attribute arguments", "@inlinable\npublic func f() {}"},
    {"attribute arguments", "@objc (x) func f() {}"},
    {"attribute arguments", "@available (iOS 13, *) func f() {}"},
    {"attribute arguments", "@inline (never) func f() {}"},
    {"attribute arguments", "struct S { var x: Int { @inline (never) get { 1 } } }"},
    {"attribute arguments", "@_spi (A) public func f() {}"},
    {"attribute arguments", "let x: @convention (c) () -> Void"},
    {"attribute arguments", "let x: @isolated (any) () -> Void"},
    {"attribute arguments", "let x: @differentiable (reverse) () -> Void"},
    {"attribute arguments", "struct S { var a: Int; var x: Int { @storageRestrictions\n(initializes: a) init { } get { 1 } } }"},
    {"attribute arguments", "@objc(x) func f() {}"},
    {"attribute arguments", "@objc(::) func f() {}"},
    {"attribute arguments", "@objc(:) func f() {}"},
    {"attribute arguments", "@objc(a:b:) func f() {}"},
    {"attribute arguments", "@objc(for:_:) func f() {}"},
    {"attribute arguments", "@objc($a) func f() {}"},
    {"attribute arguments", "@inline(/* why */ never) func f() {}"},
    {"attribute arguments", "@inline(`never`) func f() {}"},
    {"attribute arguments", "@_optimize(none) func f() {}"},
    {"attribute arguments", "@exclusivity(checked) var x = 1"},
    {"attribute arguments", "@_inheritActorContext func f() {}"},
    {"attribute arguments", "@_nonSendable(_assumed) struct S {}"},
    {"attribute arguments", "@export(interface) func f() {}"},
    {"attribute arguments", "@nonexhaustive(warn) enum E {}"},
    {"attribute arguments", "@_spi(_) func f() {}"},
    {"attribute arguments", "@c(a) func f() {}"},
    {"attribute arguments", "@_cdecl(\"a\") func f() {}"},
    {"attribute arguments", "@_silgen_name(raw: \"a\") func f()"},
    {"attribute arguments", "@section(\"a\") let x = 1"},
    {"attribute arguments", "@_alignment(0x10) struct S {}"},
    {"attribute arguments", "@backDeployed(before: iOS 13.1.2, macOS 12, *) func f() {}"},
    {"attribute arguments", "@backDeployed(before: MyRelease 1.0) func f() {}"},
    {"attribute arguments", "@_originallyDefinedIn(module: \"A\", iOS 13) struct S {}"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a, b, accesses: c) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(accesses: b, initializes: a) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a, accesses) init { } get { 1 } } }"},
    {"attribute arguments", "let x: @convention(block, cType: \"a\") () -> Void"},
    {"attribute arguments", "let x: @convention(witness_method: P) () -> Void"},
    {"attribute arguments", "@attached(peer) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: arbitrary, named(init(a:_:)), prefixed(_), suffixed(`a`), named(==), named(/)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, conformances: A::P, P & Q, any R, names: overloaded) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named(a), conformances: P) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, conformances: ~Copyable, [P], () -> Void) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@freestanding(expression) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@freestanding(declaration, names: named(a), prefixed(b)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@_lifetime(borrow a, copy b, &c) func f() {}"},
    {"attribute arguments", "@_lifetime(self: a) func f() {}"},
    {"attribute arguments", "@_lifetime(immortal) func f() {}"},
    {"attribute arguments", "@diagnose(a, as: warning, reason: \"x\") func f() {}"},
    {"attribute arguments", "@_private(sourceFile: \"a\") import A"},
    {"attribute arguments", "@_preInverseGenerics(except: ~Copyable) func f() {}"},
    {"attribute arguments", "@_dynamicReplacement(for: f(a:_:)) func g() {}"},
    {"attribute arguments", "@_typeEraser(A<B>) protocol P {}"},
    {"attribute arguments", "@_implements(P<Int>, f(a:)) func g() {}"},
    {"attribute arguments", "@_implements\n(P, +) func g() {}"},
    {"attribute arguments", "@specialized(where T == Int, U: P) func f<T, U>(_ t: T) {}"},
    /* attribute positions */
    {"attribute positions", "struct S { @State(wrappedValue: 1, a: 2) var x: Int }"},
    {"attribute positions", "@Environment(\\.a.b, c: .d) var x: Int"},
    {"attribute positions", "@Foo({ @Bar(1) x in x }, y: [1: 2],) var x = 1"},
    {"attribute positions", "@Foo(\"a\\(b)\", 1...2, a ? b : c) func f() {}"},
    {"attribute positions", "@A.Foo<Int>.Bar(-1) struct T {}"},
    {"attribute positions", "@MainActor(unsafe) func f() {}"},
    {"attribute positions", "let x: @Foo(a: 1) Int"},
    {"attribute positions", "@Foo.Type var x = 1"},
    {"attribute positions", "@Foo.final var x = 1"},
    {"attribute positions", "@M::final var x = 1"},
    {"attribute positions", "func f(x: @isolated(any) () -> Void, y: @nonisolated Int) {}"},
    {"attribute positions", "@unsafe @safe @Sendable func f() {}"},
    {"attribute positions", "@rethrows protocol P {}"},
    {"attribute positions", "let c = { @MainActor @Sendable (x: Int) in 1 }"},
    {"attribute positions", "extension S: @unchecked Sendable, @retroactive P, @preconcurrency Q {}"},
    {"attribute positions", "let x: @convention(c) @Sendable (@escaping () -> Void) -> Void"},
    {"attribute positions", "@objc @available(*, unavailable) extension S {}"},
    {"attribute positions", "enum E { case a(x: @escaping () -> Void, @Foo Int) }"},
    {"attribute positions", "struct S<@Foo T: P> where T: @Foo Q {}"},
    {"attribute positions", "@available(*, renamed: \"foo()\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"A.B.foo(a:_:)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"getter:A.foo(self:)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo.\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"A..foo\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"init(class:)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"+=\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"né\") func f() {}"},
    {"attribute positions", "@available(iOS, deprecated: 13, unavailable, message: \"a\\n\") func f() {}"},
    {"attribute positions", "@available(iOS, deprecated, deprecated: 13) func f() {}"},
    {"attribute positions", "@available(iOS, introduced: 13, noasync, renamed: \"a\") func f() {}"},
    {"attribute positions", "@available(open, unavailable) func f() {}"},
    {"attribute positions", "@available(*, unavailable) precedencegroup A {}"},
    {"attribute positions", "struct S { @available(*, unavailable) static prefix func - (a: S) {} }"},
    /* closures as operands */
    {"closures as operands", "foo { 1 }.x { 3 }"},
    {"closures as operands", "foo { 1 }(2) { 3 }"},
    {"closures as operands", "foo { 1 }[2] { 3 }"},
    {"closures as operands", "foo() { 1 } { 2 }"},
    {"closures as operands", "let x = a[1] { 2 } { 3 }"},
    {"closures as operands", "#foo { 1 } { 2 }"},
    {"closures as operands", "#foo { 1 }\n{ 2 }"},
    {"closures as operands", "func g() { f {}\n{} }"},
    {"closures as operands", "func g() { let a = foo { 1 }\n{ 2 } }"},
    {"closures as operands", "func g() { var a = 1\n{ 2 } }"},
    {"closures as operands", "var a = foo { 1 } { didSet { } }"},
    {"closures as operands", "if xs.contains { $0 } { body }"},
    {"closures as operands", "if foo() { 1 } { 2 }"},
    /* if and switch expressions */
    {"if and switch expressions", "let v = if a { 1 } else { 2 }\n.foo()"},
    {"if and switch expressions", "let v = if a { 1 } else { 2 } as Int"},
    {"if and switch expressions", "let v = if a { 1 } else { 2 } + 1"},
    {"if and switch expressions", "foo((if a { 1 } else { 2 }).foo)"},
    {"if and switch expressions", "var v: Int = if a { 1 } else { 2 } { didSet {} }"},
    {"if and switch expressions", "let v = switch a { default: 1 }\n.foo()"},
    /* closures after literals and key paths */
    {"closures after literals and key paths", "let x = (\\.b) { 1 }"},
    {"closures after literals and key paths", "foo(\\.a) { 1 }"},
    {"closures after literals and key paths", "var x = \\.b { didSet {} }"},
    {"closures after literals and key paths", "if x == \\.b { }"},
    {"closures after literals and key paths", "let x = [1] { 2 }"},
    {"closures after literals and key paths", "foo([1: 2] { 2 })"},
    {"closures after literals and key paths", "let x = /a/ { 1 }"},
    {"closures after literals and key paths", "func g() { for x in [1, 2] { } }"},
    {"closures after literals and key paths", "if x == [1] { }"},
    {"closures after literals and key paths", "switch [1] { default: 1 }"},
    {"closures after literals and key paths", "var x = [1] { didSet {} }"},
    /* closure headers */
    {"closure headers", "let x = { open in 1 }"},
    {"closure headers", "let x = { get, set in 1 }"},
    {"closure headers", "let x = { any in 1 }"},
    {"closure headers", "let x = { async in 1 }"},
    {"closure headers", "let x = { async, b in 1 }"},
    {"closure headers", "let x = { async async in 1 }"},
    {"closure headers", "let x = { async throws in 1 }"},
    {"closure headers", "let x = { async -> Int in 1 }"},
    {"closure headers", "let x = { [a] async in 1 }"},
    {"closure headers", "let x = { a throws in 1 }"},
    {"closure headers", "let x = { () in 1 }"},
    {"closure headers", "let x = { @Foo.Bar a in 1 }"},
    {"closure headers", "let x = { @MainActor [a] b -> Int in 1 }"},
    {"closure headers", "f { x = (a) -> b }"},
    /* closure parameters */
    {"closure parameters", "let x = { (a, b,) in 1 }"},
    {"closure parameters", "let x = { (self) in 1 }"},
    {"closure parameters", "let x = { (_ class: Int) in 1 }"},
    {"closure parameters", "let x = { ($x, $y) in 1 }"},
    {"closure parameters", "let x = { (a: inout Int) in 1 }"},
    {"closure parameters", "let x = { ([Int], a) in 1 }"},
    {"closure parameters", "let x = { ((Int) -> Int) in 1 }"},
    {"closure parameters", "let x = { ((@Sendable () -> Void)) in 1 }"},
    {"closure parameters", "let x = { ((@MainActor (Int, Int) -> Int)) in 1 }"},
    {"closure parameters", "let x = { (sending a) in 1 }"},
    {"closure parameters", "let x = { (isolated _ a: Int) in 1 }"},
    {"closure parameters", "let x = { (sending: Int) in 1 }"},
    /* closure captures */
    {"closure captures", "let x = { [weak weak] in 1 }"},
    {"closure captures", "let x = { [unowned (safe) a] in 1 }"},
    {"closure captures", "let x = { [unowned(unsafe) a = b] in 1 }"},
    {"closure captures", "let x = { [get, open = 1] in 1 }"},
    {"closure captures", "let x = { [weak `self`, $a] in 1 }"},
    /* contextual words in expressions */
    {"contextual words in expressions", "let x = each\nlet y = 2"},
    {"contextual words in expressions", "let x = each as Int"},
    {"contextual words in expressions", "let x = each is Int"},
    {"contextual words in expressions", "f { each $0 }"},
    {"contextual words in expressions", "f { copy $0 }"},
    {"contextual words in expressions", "let x = consume copy a"},
    {"contextual words in expressions", "if unsafe { }"},
    {"contextual words in expressions", "if a && unsafe { }"},
    {"contextual words in expressions", "for x in unsafe { }"},
    {"contextual words in expressions", "switch unsafe { default: break }"},
    {"contextual words in expressions", "let x = [unsafe]"},
    {"contextual words in expressions", "let x = [unsafe: unsafe]"},
    {"contextual words in expressions", "let x = \"\\(unsafe)\""},
    {"contextual words in expressions", "for unsafe in a { }"},
    {"contextual words in expressions", "for await unsafe in a { }"},
    {"contextual words in expressions", "for unsafe: Int in a { }"},
    {"contextual words in expressions", "for unsafe x in a { }"},
    {"contextual words in expressions", "let x = unsafe { 1 }"},
    {"contextual words in expressions", "let x: S = unsafe .bar"},
    {"contextual words in expressions", "let x: S = unsafe .init(1)"},
    {"contextual words in expressions", "let x: S = unsafe/*.c*/.bar"},
    {"contextual words in expressions", "let x = unsafe.bar"},
    {"contextual words in expressions", "let x = unsafe . bar"},
    {"contextual words in expressions", "let x = unsafe ./*c*/bar"},
    {"contextual words in expressions", "let x = unsafe .\nbar"},
    {"contextual words in expressions", "let x = unsafe\n.bar"},
    {"contextual words in expressions", "let x = unsafe . 0"},
    /* prefix operators */
    {"prefix operators", "let x = -await"},
    {"prefix operators", "let x = !await as Int"},
    {"prefix operators", "let x = !(await a)"},
    {"prefix operators", "let x = !await(a)"},
    {"prefix operators", "let x = a + await b"},
    {"prefix operators", "let x = -\\.a"},
    {"prefix operators", "let x = !if a { 1 } else { 2 }"},
    /* double question marks */
    {"double question marks", "let x = a?\?.b"},
    {"double question marks", "let x = a?\?[1]"},
    {"double question marks", "let x = a?\?"},
    {"double question marks", "let x = (a)?\?(b)"},
    {"double question marks", "let x = a\n?\? b"},
    {"double question marks", "let x = a/**/?\? b"},
    {"double question marks", "let x = a?\? + b"},
    {"double question marks", "let x = a ?\? b"},
    /* argument labels */
    {"argument labels", "foo { 1 } $b: { 2 }"},
    {"argument labels", "foo { 1 } `default`: { 2 }"},
    {"argument labels", "foo { 1 } case: { 2 }"},
    {"argument labels", "foo($a: 1)"},
    {"argument labels", "foo($a:)"},
    {"argument labels", "foo(default: 1, self: 2)"},
    {"argument labels", "func g() { switch a { case 1: foo { 1 }\ndefault: { 2 }() } }"},
    /* operators as values */
    {"operators as values", "f(+)"},
    {"operators as values", "f(a: + , b)"},
    {"operators as values", "let x = (?\?)"},
    {"operators as values", "let x = [(+)]"},
    {"operators as values", "let x = a[...]"},
    {"operators as values", "a[+] = 1"},
    /* arrows in expressions */
    {"arrows in expressions", "let x = (Int) -> Void"},
    {"arrows in expressions", "let x = (Int) async throws -> Void"},
    {"arrows in expressions", "let x = (Int)\nthrows -> Void"},
    {"arrows in expressions", "f((Int) -> Void)"},
    {"arrows in expressions", "let x = [Int -> Void]()"},
    {"arrows in expressions", "let x = (a -> b).self"},
    {"arrows in expressions", "let x = a -> b -> c"},
    {"arrows in expressions", "a._"},
    /* number tokens */
    {"number tokens", "let a = 0xFF + 0b01 + 0o7 + 0x1P3"},
    {"number tokens", "let a = t.0 + t.0.1 + t.0.1.2"},
    {"number tokens", "let a = t\n.0"},
    {"number tokens", "let a = t.1_0"},
    {"number tokens", "let a = \\.0.1"},
    {"number tokens", "let a = b ? 0.5 : 0.3"},
    /* identifier tokens */
    {"identifier tokens", "let a = $b"},
    {"identifier tokens", "let a = b.$c"},
    {"identifier tokens", "let a = b?.$c"},
    {"identifier tokens", "let a = b.$0a"},
    {"identifier tokens", "let a = \\.$b"},
    {"identifier tokens", "let a = b._"},
    {"identifier tokens", "let a = \\Foo._"},
    {"identifier tokens", "let f = { $0a in b }"},
    {"identifier tokens", "let f = { (x) in $0a }"},
    {"identifier tokens", "f($a: 1)"},
    {"identifier tokens", "let `$` = 1"},
    {"identifier tokens", "let `a b` = 1"},
    {"identifier tokens", "let `+a` = 1"},
    {"identifier tokens", "let `é+` = 1"},
    {"identifier tokens", "switch x { case .$a: b; default: c }"},
    /* space characters */
    {"space characters", "let a = \"b\""},
    {"space characters", "let a = \"\"\"\n\tb\tc\n\t\"\"\""},
    {"space characters", "let a = b"},
    /* regex literals */
    {"regex literals", "let a = f(/b.c).g(/b.d)"},
    {"regex literals", "let a = (/b.c, /b.d)"},
    {"regex literals", "let a = f(/b, c) / d"},
    {"regex literals", "let a = /(b)/"},
    {"regex literals", "let a = #/[)]/#"},
    /* spaces around dots */
    {"spaces around dots", "foo.bar"},
    {"spaces around dots", "foo . bar"},
    {"spaces around dots", "foo .bar"},
    {"spaces around dots", "foo\n.bar"},
    {"spaces around dots", "foo\n. bar"},
    {"spaces around dots", "let a = b/*c*/.d"},
    {"spaces around dots", "let a = b/*c*/./*d*/e"},
    {"spaces around dots", "let a = .bar"},
    {"spaces around dots", "let a = . bar"},
    {"spaces around dots", "let a = b? .c"},
    {"spaces around dots", "let a = \\Foo .baz"},
    {"spaces around dots", "let a: Foo .Bar"},
    {"spaces around dots", "let a: Foo\n.Bar"},
    {"spaces around dots", "switch x { case . a: b; default: c }"},
    {"spaces around dots", "import Foo.Bar"},
    {"spaces around dots", "import Foo . Bar"},
    {"spaces around dots", "let a = b ? .c : .d"},
    {"spaces around dots", "#if swift(>=99)\na. b\n#endif"},
    /* type prefixes */
    {"type prefixes", "let a: any P"},
    {"type prefixes", "let a: any (any P)"},
    {"type prefixes", "let a: any any"},
    {"type prefixes", "let a: any\nP"},
    {"type prefixes", "let a: any P & Q"},
    {"type prefixes", "let a: any (() -> P)"},
    {"type prefixes", "let a: (any P)?"},
    {"type prefixes", "func f() -> P & Q {}"},
    {"type prefixes", "func f() -> P&Q {}"},
    {"type prefixes", "func f() -> P& Q {}"},
    {"type prefixes", "func f() -> P &\nQ {}"},
    {"type prefixes", "let a: each T.Type"},
    {"type prefixes", "let a: each (T)"},
    {"type prefixes", "let a: repeat (each T)"},
    {"type prefixes", "let a: Foo<- 3>"},
    {"type prefixes", "let a: required"},
    {"type prefixes", "let a: [override]"},
    {"type prefixes", "let a: Swift ::Int"},
    {"type prefixes", "let a: Swift :: Int"},
    {"type prefixes", "let a = Swift ::print(3)"},
    {"type prefixes", "let a = `Foo`::bar"},
    {"type prefixes", "let a: (any: Int, each: Int)"},
    {"type prefixes", "struct S: nonisolated P {}"},
    /* types as values */
    {"types as values", "let a = [any P]()"},
    {"types as values", "let a = [any P: Int]()"},
    {"types as values", "let a = [any P & Q]()"},
    {"types as values", "let a = [any P.Type]()"},
    {"types as values", "let a = [any P].self"},
    {"types as values", "let a = [any ~Copyable]()"},
    {"types as values", "let a = [any (P & Q)]()"},
    {"types as values", "let a = [any]"},
    {"types as values", "let a = [any: 1]"},
    {"types as values", "let a = [any.foo]"},
    {"types as values", "let a = [any(1)]"},
    {"types as values", "let a = [any (1)]"},
    {"types as values", "let a = any ~Copyable"},
    {"types as values", "let a = f(\\.a) { }"},
    {"types as values", "let a = \\.a.b(c)"},
    /* import paths */
    {"import paths", "import struct Foo . Bar"},
    {"import paths", "import Foo . /*c*/ Bar"},
    /* strings, directives and conditions */
    {"strings, directives and conditions", "let s = \"\\(a,)\""},
    {"strings, directives and conditions", "let s = \"\\(a, b: 1,) \\(c)\""},
    {"strings, directives and conditions", "let s = \"\\(\"\"\"\na\n\"\"\")\""},
    {"strings, directives and conditions", "let s = #\"\\#(\"\"\"\n  a \\(b\n  )\n  \"\"\")\"#"},
    {"strings, directives and conditions", "let s = \"\"\"\n  \\(a +\n    b) \\(\"x \\(c)\")\n  \"\"\""},
    {"strings, directives and conditions", "let s = \"\"\"\na\tb\n\"\"\""},
    {"strings, directives and conditions", "let x = #selector(A.foo(_:b:))"},
    {"strings, directives and conditions", "let x = #selector(foo as (A) -> () -> Void)"},
    {"strings, directives and conditions", "let x = #selector(getter : a)"},
    {"strings, directives and conditions", "let x = [#selector (setter: A.b), #selector(getter), #selector((a))]"},
    {"strings, directives and conditions", "let x = #keyPath(self.a)"},
    {"strings, directives and conditions", "let x = [#keyPath(self), #keyPath(A.default), #keyPath(A.init), #keyPath(`a`.b)]"},
    {"strings, directives and conditions", "let x = #keyPath(a . b(c:).$d)"},
    {"strings, directives and conditions", "a: while x { break a }"},
    {"strings, directives and conditions", "while x { break\ncontinue }"},
    {"strings, directives and conditions", "while x { switch y { case 1: continue case 2: break default: continue } }"},
    {"strings, directives and conditions", "#if !!a && !(!b) || !!!os(iOS)\nlet b = 1\n#endif"},
    {"strings, directives and conditions", "if case let a: Int = b { }"},
    {"strings, directives and conditions", "if let a = b, c, d == e { }"},
    {"strings, directives and conditions", "if a, b = c { }"},
    {"strings, directives and conditions", "if let a = b, c.d = e { }"},
    {"strings, directives and conditions", "if #available (iOS 13, *) { }"},
    {"strings, directives and conditions", "for (var a, b) in c { }"},
    {"strings, directives and conditions", "for case (let a, b) in c { }"},
    {"strings, directives and conditions", "func f() {\n  #warning(\"a\") // why\n  #warning(\"b\") /* c */\n#sourceLocation(file: \"a\", line: 1)\n}"},
    {"strings, directives and conditions", "let a = #imageLiteral(resourceName: \"a\")"},
    {"strings, directives and conditions", "a\n#if (b\n|| c)\n.d\n#endif"},
    {"strings, directives and conditions", "switch x {\n#if a\n#warning(\"c\")\ncase 1: b()\n#else\ncase 2: b()\n#endif\ndefault: b()\n}"},
    {"strings, directives and conditions", "switch x {\ncase 1: b()\n#if a\nc()\n#endif\nd()\n#if a\ncase 2: b()\n#endif\n#if a\n#endif\ncase 3: b()\n}"},
    {"strings, directives and conditions", "switch x {\n#if (a\n  && b)\ncase 1: b()\n#endif\n}"},
    /* closures inside conditions */
    {"closures inside conditions", "if let a = if x { h { 1 } } else { nil } { h { 1 } }"},
    {"closures inside conditions", "if switch x { case 1: h { true }\ndefault: false } { }"},
    {"closures inside conditions", "for x in if y { h { 1 } } else { [] } where z { }"},
    {"closures inside conditions", "guard let a = if x { h { 1 } } else { nil } else { }"},
    {"closures inside conditions", "if x { h { 1 } } else if h { }"},
    /* anonymous arguments in nested declarations */
    {"anonymous arguments in nested declarations", "let a = { x in struct S { var b = $0; init() { $0 } } }"},
    {"anonymous arguments in nested declarations", "let a = { x in var b: Int { $0 } }"},
    {"anonymous arguments in nested declarations", "let a = { x in var b = 1 { didSet { $0 } } }"},
    {"anonymous arguments in nested declarations", "let a = { x in func f(b: Int = $0) { $0 } }"},
    /* names after @ and # */
    {"names after @ and #", "@`a b` struct S {}"},
    {"names after @ and #", "@été struct S {}"},
    {"names after @ and #", "#été(1)"},
    {"names after @ and #", "struct S { #été }"},
    /* payload patterns */
    {"payload patterns", "switch x { case A.b(let y)?\?: break; case A.b(let y)? as T: break; default: break }"},
    /* attributes that need arguments */
    {"attributes that need arguments", "let a: @convention(c) () -> Void"},
    {"attributes that need arguments", "let a: @isolated(any) () -> Void"},
    /* cheap look-ahead */
    {"cheap look-ahead", "let x = /a/*b*/"},
    {"cheap look-ahead", "let x = /a//b"},
    {"cheap look-ahead", "let x = f(/a, /b//c\n)"},
    {"cheap look-ahead", "func f() { final\nisolated\nopen\nx() }"},
    {"cheap look-ahead", "func f() { dynamic\ndynamic\ndynamic { final class C {} } }"},
    {"cheap look-ahead", "isolated\n_const\nlet x = 1"},
    {"cheap look-ahead", "#if !A && swift(>=5) || (B && !C) || canImport(D)\nlet x = 1\n#endif"},
    {"cheap look-ahead", "#if A && swift(>=99) && what(is: this)\nlet x = = 1\n#endif"},
    {"cheap look-ahead", "if a { } else if b { 1 } else if let c = d { 2 } else { 3 }"},
    {"cheap look-ahead", "let x = if a { 1 } else if b { 2 } else { 3 }"},
    {"cheap look-ahead", "func f(_ x: @escaping @Sendable @MainActor () -> Void, y: @autoclosure @escaping () -> Int) {}"},
    {"cheap look-ahead", "let x = { (a: (Int) throws(E) -> Void) throws(F) -> Int in 1 }"},
    {"cheap look-ahead", "let x = [{ [a = [1, [2]], b] in 1 }, { [c] (d, e) in 2 }]"},
    {"cheap look-ahead", "if xs.contains { { 1 }() } { }"},
    {"cheap look-ahead", "let x = a<b, c<d, e>>(f)"},
    /* tree_types */
    {"tree_types", "struct A<T> { struct B {} }\nprotocol P {}\nlet a: any P? = nil\nlet b: [any P?] = []\nfunc f() -> some P? { nil }"},
    {"tree_types", "func g<T: ~Swift.Copyable>(_ x: borrowing T) {}"},
    {"tree_types", "var a, b: Int, c = 1, d, e: String?"},
    {"tree_types", "let u = (D<Int> & Sendable).self, v = [D<Int> & P]()"},
    {"tree_types", "let u = a<b> & c"},
    {"tree_types", "let s = \"\\\\(D<Int>.self) \\\\(D<Int>)\""},
    {"tree_types", "let u = [[3]].count + [(1, 2)].count + [[1]: 2].count"},
    {"tree_types", "let consuming = 1, sending = 2\nlet u = (consuming) + (sending), v = (consuming, sending), w = (consuming).magnitude"},
    /* tree_exprs */
    {"tree_exprs", "func f<each T>(_ x: repeat each T) { var n = 0; repeat n += g(each x); repeat _ = (each x).a; _ = (repeat g(each x) + 1) }"},
    {"tree_exprs", "func f() throws { var v = 0; try v = g(); try v += g() + 1; unsafe v = 1 }"},
    {"tree_exprs", "func f() async { var v = 0; await v = g(); await a.b = c }"},
    {"tree_exprs", "let u = s[1] { 2 }, v = s[a: 1] { 2 } b: { 3 }, w = s[0] { 1 }.c"},
    {"tree_exprs", "var a = s[1] { didSet { } }"},
    {"tree_exprs", "if s[0] { }"},
    {"tree_exprs", "let u = (\\S.Type.init(val: 1), \\S.f(a:b:), \\Int.byteSwapped.signum(), \\A.B<C>.d, \\A?, \\A?\?.b, \\A.b?\?)"},
    {"tree_exprs", "func f() { unsafe(a); unsafe[a]; unsafe (a) + 1 }"},
    {"tree_exprs", "a &<<= b; a &>>= b; a .&= b; let u = a .== b .| c .< d"},
    {"tree_exprs", "f(`inout`: 1) { 2 } `in`: { 3 }"},
    /* tree_stmts */
    {"tree_stmts", "switch x { case .a(let y)?: 1; case .b(let z)?\?: 2; case E<Int>.c(let w)?: 3; default: 4 }"},
    {"tree_stmts", "if case .card(let card)? = x { }"},
    {"tree_stmts", "if case A.B.c(let y, z: _) = x { }"},
    {"tree_stmts", "switch x { case .a(let y) as T: 1; default: 2 }"},
    {"tree_stmts", "func f() { return\ndo { b } }"},
    {"tree_stmts", "func f() { return\nrepeat { a } while b }"},
    {"tree_stmts", "func f() { return\nrepeat { a } while b\nc }"},
    /* attribute argument spacing */
    {"attribute argument spacing", "struct S { @PD (1) var x: Int }"},
    {"attribute argument spacing", "struct S { @A.B (1) var x: Int }"},
    {"attribute argument spacing", "@foo (x)\nvar y = 1"},
    {"attribute argument spacing", "@foo (1) struct A {}"},
    {"attribute argument spacing", "func f(@PD (y) x: Int = 1, z: Int) {}"},
    {"attribute argument spacing", "struct S { var x: Int { @PD (x) mutating get { 1 } } }"},
    {"attribute argument spacing", "x = { @PD (a) b in 1 }"},
    {"attribute argument spacing", "f { @MainActor (x) in }"},
    {"attribute argument spacing", "f { @MainActor (x: Int, y: Int) async throws -> Int in }"},
    {"attribute argument spacing", "let x: @MainActor (Int) throws(E) -> Int"},
    {"attribute argument spacing", "enum E { case a(@MainActor (Int) -> Void) }"},
    {"attribute argument spacing", "func f(_ x: @PD (Int) () -> A) {}"},
    /* attributes split by #if */
    {"attributes split by #if", "struct S {\n@a\n#if FOO\n@b\n#else\n@c\n#endif\n@d\nfunc a() {}\n}"},
    {"attributes split by #if", "func f() {\n@a\n#if FOO\n@b\n#endif\nfunc a() {}\n}"},
    {"attributes split by #if", "@a\n#if FOO\n@b\n#if BAR\n@c\n#endif\n#endif\nfunc a() {}"},
    /* repeated attributes */
    {"repeated attributes", "@available(iOS 1, *) @available(macOS 11, *) func f() {}"},
    {"repeated attributes", "@_spi(A) @_spi(B) public func f() {}"},
    {"repeated attributes", "@a @a var x = 1"},
    /* actor on two lines */
    {"actor on two lines", "actor\nA: B {}"},
    {"actor on two lines", "actor\nA where T: P {}"},
    {"actor on two lines", "public actor\nA {}"},
    {"actor on two lines", "let x = actor"},
    {"actor on two lines", "actor\n.foo()"},
    /* operator after a pattern */
    {"operator after a pattern", "switch x { case .a...: b() }"},
    {"operator after a pattern", "switch x { case (.a...): b() }"},
    {"operator after a pattern", "switch x { case .a%%: b() }"},
    {"operator after a pattern", "switch x { case (1)...: b() }"},
    {"operator after a pattern", "switch x { case .a?: b() }"},
    {"operator after a pattern", "do {} catch let e as A where e.x() {}"},
    /* specifiers in types */
    {"specifiers in types", "struct A: nonisolated P, nonisolated Q {}"},
    {"specifiers in types", "struct A: @preconcurrency nonisolated P {}"},
    {"specifiers in types", "func f(x: consuming P) {}"},
    {"specifiers in types", "let unsafe = 1, x: nonisolated(nonsending) () async -> ()"},
    /* types as values */
    {"types as values", "x = any P.self.a"},
    {"types as values", "x = [any P]()"},
    {"types as values", "x = (any P)()"},
    {"types as values", "any P\n()"},
    /* spacing around generic arguments */
    {"spacing around generic arguments", "a < Int > ()"},
    {"spacing around generic arguments", "x = a <b> & c"},
    {"spacing around generic arguments", "f(a < b, c > (d))"},
    {"spacing around generic arguments", "f(a < b >)"},
    {"spacing around generic arguments", "if a < b, c > d {}"},
    {"spacing around generic arguments", "x = a < b ? c : d"},
    {"spacing around generic arguments", "let a = A<B<C>>\nb()"},
    {"spacing around generic arguments", "f(a < b, c > d)"},
    {"spacing around generic arguments", "invoke(\\S.add(this:), \\.add(this:))"},
    /* misplaced directives and suffixes */
    {"misplaced directives and suffixes", "#if (\nFOO)\n#endif"},
    {"misplaced directives and suffixes", "x = a ?.b : .c"},
    {"misplaced directives and suffixes", "class C { #foo }"},
    {"misplaced directives and suffixes", "1.5as Float"},
    {"misplaced directives and suffixes", "x! = y"},
    {"misplaced directives and suffixes", "struct S { @A(1) var a { didSet {} } }"},
    {"misplaced directives and suffixes", "prefix operator ?\?"},
    {"misplaced directives and suffixes", "import `a`"},
    /* generic arguments before the next line */
    {"generic arguments before the next line", "x = a <b>\nlet y = 1"},
    {"generic arguments before the next line", "x = a <b>\nif c {}"},
    {"generic arguments before the next line", "x = a < b >\npublic func f() {}"},
    {"generic arguments before the next line", "x = a <b>\nasync let y = 1"},
    {"generic arguments before the next line", "switch y { case 1: x = a <b>\ndefault: c() }"},
    {"generic arguments before the next line", "switch y { case 1: x = a <b>\n@unknown default: c() }"},
    {"generic arguments before the next line", "struct S { let a = b <C>\ninit() {} }"},
    {"generic arguments before the next line", "x = a < b\nlet c = d > (e)"},
    {"generic arguments before the next line", "x = a < b >\n  c"},
    /* skipped branch starting with a string */
    {"skipped branch starting with a string", "#if swift(>=99)\n\"\\(x)\" some new syntax\n#endif\nlet y = 1"},
    {"skipped branch starting with a string", "func f() {\n#if compiler(>=99)\n\"\\(x)\" new \"\\(y)\" (\n#else\na()\n#endif\nb()\n}"},
    {"skipped branch starting with a string", "x = \"a \\(b)\"\n#if swift(>=99)\n\"\"\"\n\\(x)\n\"\"\" new\n#endif"},
    /* attributes before async let */
    {"attributes before async let", "func f() async {\n@a async let x = 1\n@a @b\nasync let y = 1\nawait (x, y)\n}"},
    {"attributes before async let", "@a async let x = 1"},
    {"attributes before async let", "struct S { async let x = 1 }"},
    {"attributes before async let", "struct S { func async() {} }"},
    {"attributes before async let", "@a func async() {}"},
    {"attributes before async let", "var x: any (P & Q?)"},
    {"attributes before async let", "var x: (any P & Q)?"},
    /* valid_code */
    {"valid_code", "@A (1) var x: Int"},
    {"valid_code", "struct S { @A(1) @B (b: 2) private var x = 1; @C /* c */ (3)\nvar y = 2 }"},
    {"valid_code", "@A (\"a\", b: [1])\nfunc f(@B (0...1) x: Int, @C (1) _ y: Int) { }"},
    {"valid_code", "#if a\n@A (1)\n#endif\nstruct S { }"},
    {"valid_code", "let f = { @A (x: Int) in x }, g = { @A (x) async in x }, h = { @A (x: Int) -> Int in x }"},
    {"valid_code", "actor\nFoo: P { private var x = 1 }"},
    {"valid_code", "func f() { let a = actor\nb() }"},
    {"valid_code", "func j(_ f: nonisolated (nonsending) () async -> Void) { }"},
    {"valid_code", "let a: unsafe\nlet b: isolated\nfunc f() { }"},
    {"valid_code", "switch a {\ncase 1: package\ncase 2: b\ndefault: package.c()\n}"},
    {"valid_code", "let x = unsafe(_:), y = #selector(unsafe(a:b:)), z = unsafe(a), w = unsafe a"},
    {"valid_code", "if a.b { } .c { }"},
    {"valid_code", "while a.b { $0 } .c, d { }"},
    {"valid_code", "if #a { b } { c }"},
    {"valid_code", "guard #a { b } else { return }"},
    {"valid_code", "if #a(1) { b }"},
    {"valid_code", "if #line { b }"},
    {"valid_code", "switch a { case b { $0 }: c; case .d(e { f }): g; case .h { i }.j: k; case l where m { n }: o; default: p }"},
    {"valid_code", "switch a { case .b(c.d(_:)): e; case (+): f; case (a)?.b: g; case .h(1)?.i: j; case (a, b) ?\? c: k; default: l }"},
    {"valid_code", "switch a { case .b(_): c; case .b(_, let d): e; case (_, _)?: f; case .g(x: _)?: h; default: i }"},
    {"valid_code", "do { a } catch .b(_) { c } catch d(_:) { e }"},
    {"valid_code", "if case b { $0 } = c { }"},
    {"valid_code", "let b = x!/2/y, c = x! / 2 / y, d = (try! e) / 2 / y"},
    {"valid_code", "let a = b\n/ c / d"},
    /* trees seen by later stages */
    {"trees seen by later stages", "let a = (D<Int> & P).self"},
    {"trees seen by later stages", "let a = [D<Int> & P]()"},
    {"trees seen by later stages", "let a = b<c> & d"},
    {"trees seen by later stages", "let a = b < c && d > e"},
    {"trees seen by later stages", "let a = b<c>&d"},
    {"trees seen by later stages", "let s = \"\\(x, specifier: \"%.2f\") \\(neg: y) \\(z) \\(a, b)\""},
    {"trees seen by later stages", "let s = \"\\(x, w: 1 + 2, )\""},
    {"trees seen by later stages", "let s = \"\\(for: x)\""},
    {"trees seen by later stages", "a &<<= b + c; a &>>= b ? c : d"},
    {"trees seen by later stages", "m .&= a .== b; m .|= a .< b .& c .>= d; m .^= a .| b .^ c"},
    {"trees seen by later stages", "switch x {\n#if A\ncase 1: b()\n#elseif B\ncase 2: b()\n#endif\ndefault: c()\n}"},
    /* expression patterns that start with try or await */
    {"expression patterns that start with try or await", "func f() { if case try g() = k { } }"},
    {"expression patterns that start with try or await", "func f() { if case try? g() = k { }; a = 1 }"},
    {"expression patterns that start with try or await", "func f() { while case await g() = k { } }"},
    {"expression patterns that start with try or await", "func f() { guard case try await g() = k else { return } }"},
    {"expression patterns that start with try or await", "func f() { if case (try g(), _) = k { } }"},
    {"expression patterns that start with try or await", "func f() { if case try g({ try x = y }) = k { } }"},
    {"expression patterns that start with try or await", "func f() { for case try g() in s { } }"},
    {"expression patterns that start with try or await", "try x = y; await x += y"},
    /* #if around switch cases */
    {"#if around switch cases", "switch x {\ncase 1:\n#if A\ncase 2: b()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n#if B\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n#warning(\"x\")\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a();\n#if A\ncase 2: b()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\nb()\n#endif\n#if A\ncase 2: b()\n#else\ncase 3: b()\n#endif\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\n  #if B\ncase 2: b()\n  #endif\n#else\ncase 3: b()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1:\n#if A\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ndefault: c()\n#endif\ncase 2: b()\n}"},
    {"#if around switch cases", "switch x {\ndefault: c()\n#if A\ncase 2: b()\n#endif\n}"},
    {"#if around switch cases", "switch x {\n#if A\ncase 2:\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\n@unknown default: b()\n#endif\n}"},
    {"#if around switch cases", "let y = switch x { case 1: 2\n#if A\ncase 2: 3\n#endif\ndefault: 4 }"},
    {"#if around switch cases", "let x = 1\nswitch x {\n#if true\ncase 1:\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\n#if A\ncase 1:\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\ncase 1:\n#if true\ncase 2: break\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\ncase 1:\n#if A\ncase 2: break\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\n#if true\ncase 1:\n#else\ncase 2:\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\ncase 1:\n#if true\n#endif\ndefault: break\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\ncase 1:\n#if true\ndefault:\n#endif\n}"},
    /* names for accessors */
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get @objc(setX:) set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get } }"},
    {"names for accessors", "@objc protocol P { @objc(xx) var x: Int { @objc(isX) get } }"},
    {"names for accessors", "@objc protocol P {\n  var x: Int {\n    @objc(isX)\n    get\n    @objc(setX:)\n    set\n  }\n}"},
    {"names for accessors", "@objc protocol P { subscript(i: Int) -> Int { @objc(at:) get @objc(setAt:v:) set } }"},
    {"names for accessors", "class C: NSObject { @objc var x: Int { @objc(getX) get { 1 } @objc(setX:) set { } } }"},
    {"names for accessors", "class C: NSObject { @objc var x: Int { @objc(getX) get { 1 } } }"},
    {"names for accessors", "class C: NSObject { var x: Int = 1 { @objc(w) willSet { } @objc didSet { } } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc (getX) get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(get) get @objc(set:) set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { get @objc(setX:) set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) mutating get @objc(setX:) nonmutating set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get async } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get throws } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @available(iOS 13, *) @objc(getX) get } }"},
    {"names for accessors", "@objc protocol P { @objc optional var x: Int { @objc(getX) get } }"},
    {"names for accessors", "@objc protocol P { static var x: Int { @objc(getX) get } }"},
    {"names for accessors", "protocol P { var x: Int { @inlinable get @MainActor set } }"},
    {"names for accessors", "protocol P { var x: Int { @Foo(1) get @Foo (2) set } }"},
    {"names for accessors", "protocol P { var x: Int { @Foo<Int>(1) get } }"},
    {"names for accessors", "extension C { @objc var y: Int { @objc(isY) get { 1 } } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX)get @objc(setX:)set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @nonobjc get @objc(_:) set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(:) get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(init) get @objc(class:in:) set } }"},
    /* conditional parts and patterns */
    {"conditional parts and patterns", "let v = a\n#if A\n#if B\n.x()\n#endif\n.y()\n#endif\n.z()"},
    {"conditional parts and patterns", "let v = a\n#if A\n#if B\n#sourceLocation(file: \"x\", line: 1)\n.x()\n#endif\n#endif"},
    {"conditional parts and patterns", "let v = a.b\n#if A\n#if B\nlet c = 1\n#endif\n#endif"},
    {"conditional parts and patterns", "let v = a\n#if A\n#elseif B\n.x()\n#endif"},
    {"conditional parts and patterns", "infix operator <>\nif case a <> b + c = z { }"},
    {"conditional parts and patterns", "if case a += b = z { }"},
    {"conditional parts and patterns", "switch z { case a += b: break\ndefault: break }"},
    {"conditional parts and patterns", "if case a ? b : c = z { }"},
    {"conditional parts and patterns", "if case try f() + 1 = z { }"},
    {"conditional parts and patterns", "if case a = b = z { }"},
    {"conditional parts and patterns", "for case a + b in z { }"},
    {"conditional parts and patterns", "do { } catch a == b { }"},
    {"conditional parts and patterns", "if let a = b, x == a <+> b { }"},
    {"conditional parts and patterns", "if let a = b, x + y = a { }"},
    {"conditional parts and patterns", "let k = \\A.b [0]"},
    {"conditional parts and patterns", "let k = \\A.b [0].c"},
    {"conditional parts and patterns", "let k = \\A.b\n[0].c()"},
    {"conditional parts and patterns", "let k = \\A.b (1)"},
    {"conditional parts and patterns", "let k = \\A.b.c (1).d"},
    {"conditional parts and patterns", "let k = \\A [0]"},
    {"conditional parts and patterns", "let k = \\A.b\n#if X\n.c\n#endif\n.d"},
    {"conditional parts and patterns", "let k = \\A.0.1"},
    {"conditional parts and patterns", "let k = \\A.b?.c!.d"},
    {"conditional parts and patterns", "let k = \\A.b ?\? c"},
    {"conditional parts and patterns", "switch x {\n#if compiler(>=99)\n@future case 1: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\n#if compiler(>=99)\nfoo()\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\n#if A\n@unknown default: break\n#endif\n}"},
    {"conditional parts and patterns", "switch x {\n#if A\n#warning(\"x\")\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1: break\n#if A\n#warning(\"x\")\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\n#warning(\"x\")\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\nfoo()\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\ncase 2: break\nfoo()\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\n#endif\nfoo()\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\n@unknown default: break\n#endif\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1: break\n#if A\n@available(iOS 1, *) func f() {}\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "let y = a is Int ..< 3"},
    {"conditional parts and patterns", "switch x {\n#if !os(iOS)\ncase 1: break\n#elseif os(iOS) && A\ncase 2: break\n#else\ndefault: break\n#endif\n}"},
    {"conditional parts and patterns", "switch x { }"},
    {"conditional parts and patterns", "switch x {\n#if A\n#endif\n}"},
    {"conditional parts and patterns", "if case .a(b + c) = z { }"},
    {"conditional parts and patterns", "if case (a + b, c) = z { }"},
    {"conditional parts and patterns", "if case await a + b = z { }"},
    {"conditional parts and patterns", "guard case a ?\? b = z else { }"},
    {"conditional parts and patterns", "while case a as Int = z { }"},
    {"conditional parts and patterns", "if case a is Int = z { }"},
    /* nested conditional parts */
    {"nested conditional parts", "switch x {\n#if A\ndefault: c()\ncase 1: d()\n#endif\n}"},
    {"nested conditional parts", "switch x {\n#if A\ndefault: c()\n#endif\ncase 1: d()\n}"},
    {"nested conditional parts", "switch x {\ndefault: c()\n#if A\ncase 1: d()\n#endif\n}"},
    {"nested conditional parts", "let v = q\n#if A\n#if B\n#endif\n#endif\n.z()"},
    {"nested conditional parts", "let v = q\n.c()\n#if B\n#else\n.e()\n#endif"},
    /* conditional members after a case pattern */
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a(1)\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase A.b\n#if X\n.foo()\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase a\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\n.foo\n#endif\nwhere y: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\n.foo\n#endif\n, .b: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a\n.foo: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "if case .a\n#if X\n.foo\n#endif\n= y { }"},
    {"conditional members after a case pattern", "switch x {\ncase (.a\n#if X\n.foo\n#endif\n, 1): b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase let .a\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a.b\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a?\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a?\n.foo: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a?.foo: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase (1, 2)\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a:\n#if X\n.foo()\n#endif\ndefault: c()\n}"},
    {"conditional members after a case pattern", "do { } catch .a\n#if X\n.foo\n#endif\n{ }"},
    {"conditional members after a case pattern", "switch x {\ncase let y\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a[1]\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "for case .a\n#if X\n.foo\n#endif\nin z { }"},
};

static const Case invalid_cases[] = {
    /* numbers */
    {"numbers", "let a = 0xG"},
    {"numbers", "let a = 0b12"},
    {"numbers", "let a = 0o8"},
    {"numbers", "let a = 1.5e"},
    {"numbers", "let a = 0x1.8"},
    {"numbers", "let a = 12abc"},
    /* strings */
    {"strings", "let a = \"bad \\q escape\""},
    {"strings", "let a = \"\\u{110000}\""},
    {"strings", "let a = \"\\u{}\""},
    {"strings", "let a = \"unterminated"},
    {"strings", "let a = \"\"\"one\n  \"\"\""},
    {"strings", "let a = \"\"\"\n  one\"\"\""},
    {"strings", "let a = \"\"\"\n    one\n  two\n    \"\"\""},
    {"strings", "let a = \"\"\"\n  one \\\n  \"\"\""},
    /* names */
    {"names", "let class = 1"},
    {"names", "func for() {}"},
    {"names", "struct if {}"},
    {"names", "let $a = 1"},
    {"names", "func f(_ $a: Int) {}"},
    {"names", "let ` ` = 1"},
    {"names", "let `` = 1"},
    /* separators */
    {"separators", "let a = 1 let b = 2"},
    {"separators", "f() g()"},
    {"separators", "struct S { var a = 1 var b = 2 }"},
    {"separators", ";let a = 1"},
    {"separators", "f(1,, 2)"},
    {"separators", "f(,)"},
    {"separators", "let a = [1,, 2]"},
    /* operators */
    {"operators", "let a = b +c"},
    {"operators", "let a = b+ c"},
    {"operators", "let a = - b"},
    {"operators", "let a =b"},
    {"operators", "let a= b"},
    {"operators", "let a = b ? c"},
    {"operators", "let a = b +"},
    {"operators", "let a = b */ c"},
    /* functions */
    {"functions", "func f(inout a: Int) {}"},
    {"functions", "func f() throws async {}"},
    {"functions", "func f(_ g: () async -> Void) reasync { await g() }"},
    {"functions", "protocol P { func f(_ g: () async -> Void) reasync }"},
    {"functions", "func f() async async {}"},
    {"functions", "func f() throws throws {}"},
    {"functions", "func f(a: Int b: Int) {}"},
    {"functions", "func f(a) {}"},
    {"functions", "func f() -> {}"},
    {"functions", "func f {}"},
    {"functions", "infix func + (a: A, b: A) -> A { a }"},
    {"functions", "prefix postfix func + (a: A) -> A { a }"},
    {"functions", "func + (a: A, with b: A) -> A { a }"},
    {"functions", "func f(a: inout borrowing Int) {}"},
    /* types */
    {"types", "let f: Int -> Int"},
    {"types", "let f: (a: Int) -> Void"},
    {"types", "let t: (a b: Int, c: Int)"},
    {"types", "let p: P & any Q"},
    {"types", "let p: any"},
    {"types", "let p: some"},
    {"types", "let a: [Int"},
    {"types", "let a: [String: ]"},
    {"types", "let a:"},
    /* generics */
    {"generics", "func f<>() {}"},
    {"generics", "func f<T where T: P>(t: T) {}"},
    {"generics", "func f<T: >(t: T) {}"},
    {"generics", "struct S<T: Int & > {}"},
    {"generics", "func f<T>(t: T) where {}"},
    {"generics", "struct S<T {}"},
    /* modifiers */
    {"modifiers", "public private var a = 1"},
    {"modifiers", "public public var a = 1"},
    {"modifiers", "class C { static class func f() {} }"},
    {"modifiers", "static func f() {}"},
    {"modifiers", "struct S { class func f() {} }"},
    {"modifiers", "struct S { static init() {} }"},
    {"modifiers", "lazy lazy var a = 1"},
    /* placement */
    {"placement", "init() {}"},
    {"placement", "subscript(i: Int) -> Int { i }"},
    {"placement", "deinit {}"},
    {"placement", "struct S { case a }"},
    {"placement", "struct S { import Foo }"},
    {"placement", "struct S { extension A {} }"},
    {"placement", "func f() { import Foo }"},
    {"placement", "struct S { associatedtype A }"},
    {"placement", "struct S { x = 1 }"},
    {"placement", "enum E { case a() }"},
    {"placement", "enum E: Int { case a = f() }"},
    {"placement", "class C { deinit }"},
    /* inheritance */
    {"inheritance", "protocol P: Q, class {}"},
    {"inheritance", "class C: class {}"},
    {"inheritance", "class C: {}"},
    {"inheritance", "class C: B, {}"},
    /* properties */
    {"properties", "struct S { let a: Int { 1 } }"},
    {"properties", "struct S { var a { 1 } }"},
    {"properties", "struct S { var a: Int { get { 1 } get { 2 } } }"},
    {"properties", "struct S { var a: Int { set { } } }"},
    {"properties", "struct S { var a: Int { get } }"},
    {"properties", "struct S { var a: Int { get { 1 } _read { yield b } } }"},
    {"properties", "struct S { var a: Int { get async { 1 } set { } } }"},
    {"properties", "struct S { var a: Int { get { 1 } set async { } } }"},
    {"properties", "protocol P { var a: Int { get { 1 } } }"},
    {"properties", "protocol P { var a: Int { willSet } }"},
    {"properties", "protocol P { let a: Int { get } }"},
    {"properties", "struct S { var a: Int, b: Int { 1 } }"},
    {"properties", "struct S { var (a, b): (Int, Int) { (1, 2) } }"},
    {"properties", "struct S { subscript(i: Int) { 1 } }"},
    {"properties", "struct S { subscript(i: Int) -> Int }"},
    /* protocols */
    {"protocols", "protocol P { func f() {} }"},
    {"protocols", "protocol P { init() {} }"},
    {"protocols", "protocol P { func + (a: Self, b: Self) -> Self }"},
    /* operator declarations */
    {"operator declarations", "operator +++"},
    {"operator declarations", "prefix operator ++: AdditionPrecedence"},
    {"operator declarations", "infix operator abc"},
    {"operator declarations", "postfix operator ?a"},
    {"operator declarations", "precedencegroup A { associativity: up }"},
    {"operator declarations", "precedencegroup A { assignment: yes }"},
    {"operator declarations", "precedencegroup A { foo: bar }"},
    {"operator declarations", "precedencegroup A { higherThan: }"},
    {"operator declarations", "precedencegroup { }"},
    /* type aliases */
    {"type aliases", "typealias A"},
    {"type aliases", "typealias A: Int"},
    {"type aliases", "typealias = Int"},
    /* patterns */
    {"patterns", "let let a = 1"},
    {"patterns", "if case let .a(var b) = x {}"},
    {"patterns", "let .a = x"},
    {"patterns", "let 1 = x"},
    {"patterns", "for 1 in xs {}"},
    {"patterns", "func f() { let a? = x }"},
    /* statements */
    {"statements", "if {}"},
    {"statements", "while {}"},
    {"statements", "guard x {}"},
    {"statements", "guard else {}"},
    {"statements", "repeat { f() }"},
    {"statements", "repeat { f() } while"},
    {"statements", "for x xs {}"},
    {"statements", "for x in {}"},
    {"statements", "if x f()"},
    {"statements", "else {}"},
    {"statements", "if x {} else f()"},
    {"statements", "switch {}"},
    {"statements", "switch x { f() }"},
    {"statements", "switch x { case 1: default: f() }"},
    {"statements", "switch x { default: f(); case 1: g() }"},
    {"statements", "switch x { case: f() }"},
    {"statements", "{ f() }"},
    /* closures */
    {"closures", "f { [a.b] in 1 }"},
    {"closures", "f { (a b: Int) in b }"},
    {"closures", "f { a in $0 }"},
    {"closures", "f { [weak] in 1 }"},
    {"closures", "f { a, in a }"},
    {"closures", "f {"},
    /* key paths */
    {"key paths", "let a = \\"},
    {"key paths", "let a = \\A."},
    {"key paths", "let a = #selector"},
    {"key paths", "let a = #selector()"},
    /* attributes */
    {"attributes", "@ func f() {}"},
    {"attributes", "@available() func f() {}"},
    {"attributes", "@available(iOS) func f() {}"},
    {"attributes", "@available(iOS 15 *) func f() {}"},
    {"attributes", "@available(*, message) func f() {}"},
    {"attributes", "@available(*, message: \"a\\(b)\") func f() {}"},
    {"attributes", "@inline func f() {}"},
    {"attributes", "@inline(maybe) func f() {}"},
    {"attributes", "@inline(never) @inline(never) func f() {}"},
    {"attributes", "@escaping func f() {}"},
    {"attributes", "@unknown func f() {}"},
    {"attributes", "@objc"},
    {"attributes", "struct S { @available(iOS 15, *) }"},
    /* conditions */
    {"conditions", "#if\nlet a = 1\n#endif"},
    {"conditions", "#if DEBUG\nlet a = 1"},
    {"conditions", "#endif"},
    {"conditions", "#else"},
    {"conditions", "#if DEBUG\n#else\n#else\n#endif"},
    {"conditions", "#if DEBUG let a = 1\n#endif"},
    {"conditions", "#if DEBUG\n@available(iOS 15, *)\n#endif"},
    {"conditions", "#if DEBUG\n@available(iOS 15, *)\n#endif\nf()"},
    {"conditions", "#if DEBUG\n#endif foo"},
    /* directives */
    {"directives", "#line 1 \"a.swift\""},
    {"directives", "#sourceLocation()"},
    {"directives", "#sourceLocation(line: 1)"},
    {"directives", "if #available {}"},
    {"directives", "if #available() {}"},
    {"directives", "if #available(iOS 15,) {}"},
    /* accessors */
    {"accessors", "struct S { var x: Int { get { 1 } set(_) { } } }"},
    {"accessors", "struct S { var x: Int { get { 1 } set($x) { } } }"},
    {"accessors", "var x = 1 { didSet(in) { } }"},
    {"accessors", "struct S { var x: Int { init(self) { } get { 1 } } }"},
    {"accessors", "protocol P { var x: Int { get set(v) } }"},
    {"accessors", "var x = foo { didSet = 1 }"},
    {"accessors", "var x = foo { didSet }"},
    {"accessors", "let x = foo { willSet { } }"},
    {"accessors", "var x = foo() { get { 1 } set { } }"},
    {"accessors", "var x = foo { mutating didSet { } }"},
    {"accessors", "struct S { var x: Int { mutate { &y } } }"},
    {"accessors", "struct S { var x: Int { get { y } mutate { &y } } }"},
    {"accessors", "struct S { var x: Int { borrow { y } get { y } } }"},
    {"accessors", "struct S { var x: Int { borrow { y } set { } } }"},
    {"accessors", "struct S { var x: Int { borrow { y } mutate { &y } set { } } }"},
    {"accessors", "struct S { var x: Int { _read { 1 } mutate { 1 } } }"},
    {"accessors", "struct S { var x: Int { borrow(v) { y } } }"},
    {"accessors", "func f() { var x: Int { borrow { 1 } } }"},
    {"accessors", "protocol P { var x: Int { mutate } }"},
    {"accessors", "protocol P { var x: Int { borrow { 1 } } }"},
    {"accessors", "var x: Int { get.x }"},
    {"accessors", "var x: Int { get = 1 }"},
    {"accessors", "var x: Int { set + 1 }"},
    {"accessors", "var x: Int { _read\nreturn 1 }"},
    {"accessors", "struct S { var x: Int { borrow y } }"},
    {"accessors", "struct S { var x: Int { mutate(1) } }"},
    {"accessors", "struct S { var x: Int { borrow } }"},
    {"accessors", "struct S { var x: Int { public get { 1 } } }"},
    {"accessors", "struct S { var x: Int { static get { 1 } } }"},
    {"accessors", "struct S { var x: Int { get { 1 } nonisolated set { } } }"},
    {"accessors", "struct S { var x: Int { mutating nonmutating get { 1 } } }"},
    {"accessors", "struct S { var x: Int { __borrowing get { 1 } } }"},
    {"accessors", "struct S { var x: Int { get { 1 } set { } unsafeMutableAddress { 1 } } }"},
    {"accessors", "protocol P { subscript(i: Int) -> Int { } }"},
    /* modifier look-ahead */
    {"modifier look-ahead", "class public {}"},
    {"modifier look-ahead", "class static {}"},
    {"modifier look-ahead", "class final, x {}"},
    {"modifier look-ahead", "class nonisolated.x {}"},
    {"modifier look-ahead", "class final\nfoo()"},
    {"modifier look-ahead", "class final Foo {}"},
    {"modifier look-ahead", "class C { class final struct S {} }"},
    {"modifier look-ahead", "struct S { class open func f() {} }"},
    {"modifier look-ahead", "class C { public\n(set) var x = 1 }"},
    {"modifier look-ahead", "public (foo) var x = 1"},
    {"modifier look-ahead", "nonisolated (foo) var x = 1"},
    {"modifier look-ahead", "open(set) var x = 1"},
    {"modifier look-ahead", "public open(set) var x = 1"},
    {"modifier look-ahead", "func f() { open(set) var x = 1 }"},
    {"modifier look-ahead", "_const _const let x = 1"},
    {"modifier look-ahead", "_const @foo let x = 1"},
    {"modifier look-ahead", "_const x"},
    {"modifier look-ahead", "_local 1"},
    {"modifier look-ahead", "class C { _const }"},
    {"modifier look-ahead", "isolated x"},
    {"modifier look-ahead", "isolated isolated let x = 1"},
    {"modifier look-ahead", "isolated @foo let x = 1"},
    {"modifier look-ahead", "class C { isolated }"},
    {"modifier look-ahead", "class C { unsafe func f() {} }"},
    {"modifier look-ahead", "unsafe struct Q {}"},
    {"modifier look-ahead", "unsafe let x = 1"},
    {"modifier look-ahead", "nonisolated unsafe var x = 1"},
    {"modifier look-ahead", "class C { sending func f() {} }"},
    {"modifier look-ahead", "class C { __borrowing func f() {} }"},
    {"modifier look-ahead", "__borrowing func f() {}"},
    {"modifier look-ahead", "func f() { private var x = 1 }"},
    {"modifier look-ahead", "func f() { public func g() {} }"},
    {"modifier look-ahead", "func f() { fileprivate struct A {} }"},
    {"modifier look-ahead", "func f() { internal(set) var x = 1 }"},
    {"modifier look-ahead", "func f() { package let x = 1 }"},
    {"modifier look-ahead", "func f() { open class A {} }"},
    {"modifier look-ahead", "func f() { public #foo }"},
    {"modifier look-ahead", "let c = { private var x = 1 }"},
    {"modifier look-ahead", "if x { public let y = 1 }"},
    {"modifier look-ahead", "do { private var x = 1 }"},
    {"modifier look-ahead", "var y: Int { get { private var x = 1\nreturn x } }"},
    {"modifier look-ahead", "switch a {\ncase 1:\n  private var x = 1\n}"},
    {"modifier look-ahead", "func f() {\n#if A\nprivate var x = 1\n#endif\n}"},
    {"modifier look-ahead", "func f() { struct S { func g() { private var x = 1 } } }"},
    {"modifier look-ahead", "infix prefix operator +++"},
    {"modifier look-ahead", "postfix infix operator +++"},
    {"modifier look-ahead", "prefix postfix operator +++"},
    {"modifier look-ahead", "prefix postfix func +++(a: Int) {}"},
    {"modifier look-ahead", "public infix operator +++"},
    {"modifier look-ahead", "infix final operator +++"},
    /* declarations */
    {"declarations", "func f(: Int) {}"},
    {"declarations", "func f(a: some P, : Int) {}"},
    {"declarations", "func f(_ inout: Int) {}"},
    {"declarations", "func f(in inout: Int) {}"},
    {"declarations", "struct S { init(_ inout: Int) {} }"},
    {"declarations", "struct S { subscript(: Int) -> Int { 1 } }"},
    {"declarations", "func f(__owned a b: Int) {}"},
    {"declarations", "func f(@escaping a: () -> Void) {}"},
    {"declarations", "protocol P { func f(x: Int = 1) }"},
    {"declarations", "protocol P { init(x: Int = 1) }"},
    {"declarations", "protocol P { subscript(x: Int = 1) -> Int { get } }"},
    {"declarations", "struct S { func f() {} } ; extension S { protocol P { static func f(x: Int, y: Int = 1) } }"},
    {"declarations", "protocol P<T: Q> { associatedtype T }"},
    {"declarations", "protocol P<each T> { }"},
    {"declarations", "protocol P<let N: Int> { }"},
    {"declarations", "protocol P<> { }"},
    {"declarations", "protocol P { associatedtype each }"},
    {"declarations", "protocol P { associatedtype each T }"},
    {"declarations", "struct S<T: Self> {}"},
    {"declarations", "struct S<T: @Foo Q> {}"},
    {"declarations", "struct S<T: [Int]> {}"},
    {"declarations", "struct S<T: (Q)> {}"},
    {"declarations", "func ?(a: S, b: S) {}"},
    {"declarations", "func ->(a: S, b: S) {}"},
    {"declarations", "func .(a: S, b: S) {}"},
    {"declarations", "func ?.(a: S, b: S) {}"},
    {"declarations", "func = (a: S, b: S) {}"},
    {"declarations", "infix operator ."},
    {"declarations", "infix operator +++ : class"},
    {"declarations", "@Foo infix operator +++"},
    {"declarations", "import class Foundation"},
    {"declarations", "import self"},
    {"declarations", "import struct self.A"},
    {"declarations", "import A .B"},
    {"declarations", "import A. B"},
    {"declarations", "macro m"},
    {"declarations", "macro m<T> = #foo"},
    {"declarations", "macro m -> Int"},
    {"declarations", "enum E { case a(@Foo x: Int) }"},
    {"declarations", "enum E { case a(x: Int, @Foo _: Int) }"},
    {"declarations", "enum E { case a(inout: Int) }"},
    {"declarations", "enum E { case a(_ inout: Int) }"},
    {"declarations", "func f<T>() where 5.0 == T {}"},
    {"declarations", "func f<T>() where T: 5 {}"},
    {"declarations", "func f<T>() where -T == 5 {}"},
    {"declarations", "let x: static"},
    {"declarations", "precedencegroup class {}"},
    {"declarations", "precedencegroup $a {}"},
    {"declarations", "precedencegroup A { higherThan: Self }"},
    /* attribute arguments */
    {"attribute arguments", "@discardableResult() func f() -> Int { 1 }"},
    {"attribute arguments", "@main() struct S { }"},
    {"attribute arguments", "@testable(a) import A"},
    {"attribute arguments", "@frozen (a) struct S {}"},
    {"attribute arguments", "class C { @IBAction() func f() {} }"},
    {"attribute arguments", "struct S { var x: Int { @inlinable() get { 1 } } }"},
    {"attribute arguments", "let x: @autoclosure(any) () -> Void"},
    {"attribute arguments", "let x: @concurrent(c) () -> Void"},
    {"attribute arguments", "extension A: @unchecked() B {}"},
    {"attribute arguments", "let x: @Foo(1) -> Void"},
    {"attribute arguments", "@_cdecl func f() {}"},
    {"attribute arguments", "@attached macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@exclusivity var x = 1"},
    {"attribute arguments", "@abi func f() {}"},
    {"attribute arguments", "@specialized func f<T>(_ t: T) {}"},
    {"attribute arguments", "@backDeployed\n(before: iOS 13) func f() {}"},
    {"attribute arguments", "@objc\n(x) func f() {}"},
    {"attribute arguments", "let x: @convention\n(c) () -> Void"},
    {"attribute arguments", "@inline\n(never) func f() {}"},
    {"attribute arguments", "@objc() func f() {}"},
    {"attribute arguments", "@objc(a:b) func f() {}"},
    {"attribute arguments", "@objc(1) func f() {}"},
    {"attribute arguments", "@objc(\"a\") func f() {}"},
    {"attribute arguments", "@objc(a b) func f() {}"},
    {"attribute arguments", "@objc(a:, b:) func f() {}"},
    {"attribute arguments", "@objc(:a) func f() {}"},
    {"attribute arguments", "@objc(a,b) func f() {}"},
    {"attribute arguments", "@objc(a.b) func f() {}"},
    {"attribute arguments", "@objc($0) func f() {}"},
    {"attribute arguments", "@objc(+) func f() {}"},
    {"attribute arguments", "@inline(foo) func f() {}"},
    {"attribute arguments", "@inline(never, x) func f() {}"},
    {"attribute arguments", "@_optimize(foo) func f() {}"},
    {"attribute arguments", "@_optimize(none,) func f() {}"},
    {"attribute arguments", "@exclusivity(\"a\") var x = 1"},
    {"attribute arguments", "@export() func f() {}"},
    {"attribute arguments", "let x: @isolated(foo) () -> Void"},
    {"attribute arguments", "@_spi(A, B) func f() {}"},
    {"attribute arguments", "@_spi() func f() {}"},
    {"attribute arguments", "@_spi(class) func f() {}"},
    {"attribute arguments", "@c(_) func f() {}"},
    {"attribute arguments", "@_cdecl(a) func f() {}"},
    {"attribute arguments", "@_cdecl(#\"a\"#) func f() {}"},
    {"attribute arguments", "@_cdecl(\"\\(a)\") func f() {}"},
    {"attribute arguments", "@section(\"a\", b) let x = 1"},
    {"attribute arguments", "@_silgen_name(foo: \"a\") func f()"},
    {"attribute arguments", "@_alignment(1.5) struct S {}"},
    {"attribute arguments", "@backDeployed() func f() {}"},
    {"attribute arguments", "@backDeployed(iOS 13) func f() {}"},
    {"attribute arguments", "@backDeployed(before iOS 13) func f() {}"},
    {"attribute arguments", "@backDeployed(before: ) func f() {}"},
    {"attribute arguments", "@backDeployed(before: *) func f() {}"},
    {"attribute arguments", "@backDeployed(before: iOS) func f() {}"},
    {"attribute arguments", "@backDeployed(before: iOS 13,) func f() {}"},
    {"attribute arguments", "@backDeployed(before: iOS 13 macOS 12) func f() {}"},
    {"attribute arguments", "@backDeployed(before: iOS 13.1.2.3) func f() {}"},
    {"attribute arguments", "@_originallyDefinedIn(module: \"A\") struct S {}"},
    {"attribute arguments", "@_originallyDefinedIn(\"A\", iOS 13) struct S {}"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions() init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(foo: a) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: ) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a,) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a b) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a, initializes: b) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(initializes: a.b) init { } get { 1 } } }"},
    {"attribute arguments", "struct S { var x: Int { @storageRestrictions(accesses: 1) init { } get { 1 } } }"},
    {"attribute arguments", "let x: @convention(\"c\") () -> Void"},
    {"attribute arguments", "let x: @convention(c, d) () -> Void"},
    {"attribute arguments", "let x: @convention(c,) () -> Void"},
    {"attribute arguments", "let x: @convention(c, cType: a) () -> Void"},
    {"attribute arguments", "let x: @convention(c, cType: \"a\", b) () -> Void"},
    {"attribute arguments", "let x: @convention(c d) () -> Void"},
    {"attribute arguments", "let x: @convention(witness_method) () -> Void"},
    {"attribute arguments", "let x: @convention(c: P) () -> Void"},
    {"attribute arguments", "@attached() macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(foo) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(expression) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member names: named(a)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: ) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: foo) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named()) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named(a, b)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named(a:)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named(\"a\")) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: arbitrary(a)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, names: named(a) named(b)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, named(a)) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(member, foo: P) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, conformances: ) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, conformances: P, conformances: Q) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, names: arbitrary, conformances: P, Q) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@attached(extension, conformances: P,) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@freestanding(peer) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@freestanding(expression, declaration) macro m() = #externalMacro(module: \"A\", type: \"B\")"},
    {"attribute arguments", "@_lifetime() func f() {}"},
    {"attribute arguments", "@_lifetime(copy 0) func f() {}"},
    {"attribute arguments", "@_lifetime(a b) func f() {}"},
    {"attribute arguments", "@_lifetime(a,) func f() {}"},
    {"attribute arguments", "@diagnose(a, as: foo) func f() {}"},
    {"attribute arguments", "@diagnose(a) func f() {}"},
    {"attribute arguments", "@_private(foo: \"a\") import A"},
    {"attribute arguments", "@_preInverseGenerics(foo: A) func f() {}"},
    {"attribute arguments", "@_dynamicReplacement(for: A.f) func g() {}"},
    {"attribute arguments", "@_dynamicReplacement(f) func g() {}"},
    {"attribute arguments", "@_typeEraser(A, B) protocol P {}"},
    {"attribute arguments", "@_implements(P) func g() {}"},
    {"attribute arguments", "@_implements(P, init) func g() {}"},
    {"attribute arguments", "@specialized(T == Int) func f<T>(_ t: T) {}"},
    /* attribute positions */
    {"attribute positions", "struct S { @State(wrappedValue: 1 2) var x: Int }"},
    {"attribute positions", "@Foo(a: ) var x = 1"},
    {"attribute positions", "@Foo(a:) var x = 1"},
    {"attribute positions", "@Foo(,) var x = 1"},
    {"attribute positions", "@Foo(1 +) var x = 1"},
    {"attribute positions", "@Foo([1 2]) var x = 1"},
    {"attribute positions", "@Foo(\"\\q\") var x = 1"},
    {"attribute positions", "@Foo(let x) var x = 1"},
    {"attribute positions", "@Foo(;) var x = 1"},
    {"attribute positions", "@Environment(\\.) var x = 1"},
    {"attribute positions", "@Environment(\\.a.) var x = 1"},
    {"attribute positions", "@A.foo<Int>(1 2) func f() {}"},
    {"attribute positions", "let x: @Foo(1 2) Int"},
    {"attribute positions", "@Foo({ @Bar({ @Baz(1 2) x in x }) x in x }) var x = 1"},
    {"attribute positions", "@Foo.init(1) var x = 1"},
    {"attribute positions", "@Foo.class var x = 1"},
    {"attribute positions", "@_ var x = 1"},
    {"attribute positions", "@some var x = 1"},
    {"attribute positions", "@inout var x = 1"},
    {"attribute positions", "let x: @rethrows () -> Void"},
    {"attribute positions", "@final class C {}"},
    {"attribute positions", "@final.x var y = 1"},
    {"attribute positions", "@`final` class C {}"},
    {"attribute positions", "@weak var x: C?"},
    {"attribute positions", "struct S { @mutating func f() {} }"},
    {"attribute positions", "@nonisolated func f() {}"},
    {"attribute positions", "@isolated(any) func f() {}"},
    {"attribute positions", "@async func f() {}"},
    {"attribute positions", "@_const let x = 1"},
    {"attribute positions", "func f(@isolated x: A) {}"},
    {"attribute positions", "let c = { @final x in 1 }"},
    {"attribute positions", "let x: @final Int"},
    {"attribute positions", "let x: @objc Int"},
    {"attribute positions", "let x: @available(iOS 13, *) Int"},
    {"attribute positions", "let x: @discardableResult () -> Void"},
    {"attribute positions", "struct S: @objc P {}"},
    {"attribute positions", "extension S: @available(*, unavailable) P {}"},
    {"attribute positions", "func f() -> @frozen Int {}"},
    {"attribute positions", "let x: @owned Int"},
    {"attribute positions", "@unchecked struct S {}"},
    {"attribute positions", "@retroactive extension S: P {}"},
    {"attribute positions", "@owned var x = 1"},
    {"attribute positions", "func f(@escaping x: () -> Void) {}"},
    {"attribute positions", "let c = { @escaping in 1 }"},
    {"attribute positions", "struct S { var x: Int { @autoclosure get { 1 } } }"},
    {"attribute positions", "@objc.x var y = 1"},
    {"attribute positions", "func f<T: @Foo P>() {}"},
    {"attribute positions", "@available(*, renamed: \"\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo bar\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo(\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo(a)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo(a:b)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"getter:foo\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \".foo\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"A..B.foo\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"A.+\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"+(_:_:)\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"foo<T>\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"`foo`\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"$foo\") func f() {}"},
    {"attribute positions", "@available(*, renamed: \"1a\") func f() {}"},
    {"attribute positions", "@available(*, message: \"\\q\") func f() {}"},
    {"attribute positions", "@available(*, unavailable, deprecated) func f() {}"},
    {"attribute positions", "@available(*, deprecated, message: \"a\", noasync) func f() {}"},
    {"attribute positions", "@available(*, noasync, noasync) func f() {}"},
    {"attribute positions", "@available(unavailable, *) func f() {}"},
    {"attribute positions", "@available(iOS, *) func f() {}"},
    {"attribute positions", "@available(*, *) func f() {}"},
    {"attribute positions", "@available(class, unavailable) func f() {}"},
    {"attribute positions", "@available(iOS 13, *) infix operator +++"},
    {"attribute positions", "@objc prefix operator +++"},
    /* closures as operands */
    {"closures as operands", "f { 1 } { 2 }"},
    {"closures as operands", "let x = foo { 1 } { 2 }"},
    {"closures as operands", "f {}\n{}"},
    {"closures as operands", "foo() { 1 } { 2 } { 3 }"},
    {"closures as operands", "foo { 1 } a: { 2 } { 3 }"},
    {"closures as operands", "if foo { 1 } { 2 } { 3 }"},
    {"closures as operands", "if a.b {\n  $0\n} { }"},
    {"closures as operands", "let a: Int = foo { 1 }\n{ 2 }"},
    {"closures as operands", "struct S { let a = foo { 1 }\n{ 2 } }"},
    /* if and switch expressions */
    {"if and switch expressions", "let v = if a { 1 } else { 2 }.foo"},
    {"if and switch expressions", "let v = if a { 1 } else { 2 }(3)"},
    {"if and switch expressions", "let v = if a { 1 } else { 2 }[3]"},
    {"if and switch expressions", "let v = if a { 1 } else { 2 }!"},
    {"if and switch expressions", "foo(if a { 1 } else { 2 }.foo)"},
    {"if and switch expressions", "let v = switch a { default: 1 }.foo"},
    {"if and switch expressions", "let v = switch a { default: 1 } as Int"},
    /* closures after literals and key paths */
    {"closures after literals and key paths", "let x = \\.b { 1 }"},
    {"closures after literals and key paths", "foo(\\.a { 1 })"},
    {"closures after literals and key paths", "let x = \\.b(1) { 1 }"},
    {"closures after literals and key paths", "let x = [1] { 2 } { 3 }"},
    {"closures after literals and key paths", "let x = \"a\" { 1 }"},
    {"closures after literals and key paths", "let x = (a: b) { 1 }"},
    /* closure headers */
    {"closure headers", "let x = { self in 1 }"},
    {"closure headers", "let x = { nil in 1 }"},
    {"closure headers", "let x = { a, self in 1 }"},
    {"closure headers", "let x = { [a] self in 1 }"},
    {"closure headers", "let x = { -> Int in 1 }"},
    {"closure headers", "let x = { [a] -> Int in 1 }"},
    {"closure headers", "let x = { [a] throws -> Int in 1 }"},
    {"closure headers", "let x = { throws in 1 }"},
    {"closure headers", "let x = { rethrows in 1 }"},
    {"closure headers", "let x = { [a] throws in 1 }"},
    {"closure headers", "let x = { @MainActor -> Int in 1 }"},
    {"closure headers", "let x = { [a] @MainActor in 1 }"},
    {"closure headers", "let x = { @escaping in 1 }"},
    {"closure headers", "f { (a) -> b }"},
    {"closure headers", "f { a -> b.c() }"},
    /* closure parameters */
    {"closure parameters", "let x = { (a,, b) in 1 }"},
    {"closure parameters", "let x = { (,) in 1 }"},
    {"closure parameters", "let x = { (: Int) in 1 }"},
    {"closure parameters", "let x = { (inout) in 1 }"},
    {"closure parameters", "let x = { (_ inout: Int) in 1 }"},
    {"closure parameters", "let x = { (_ $x: Int) in 1 }"},
    {"closure parameters", "let x = { ((a, b)) in 1 }"},
    {"closure parameters", "let x = { ([Int]: Int) in 1 }"},
    {"closure parameters", "let x = { (@A) in 1 }"},
    {"closure parameters", "let x = { (@escaping a: () -> Void) in 1 }"},
    {"closure parameters", "let x = { (borrowing a) in 1 }"},
    {"closure parameters", "let x = { (isolated a: Int) in 1 }"},
    /* closure captures */
    {"closure captures", "let x = { [weak = 1] in 1 }"},
    {"closure captures", "let x = { [static] in 1 }"},
    {"closure captures", "let x = { [nil] in 1 }"},
    {"closure captures", "let x = { [weak Self] in 1 }"},
    {"closure captures", "let x = { [a,,b] in 1 }"},
    {"closure captures", "let x = { [weak lazy a] in 1 }"},
    {"closure captures", "let x = { [unowned(foo) a] in 1 }"},
    {"closure captures", "let x = { [$a = 1] in 1 }"},
    {"closure captures", "let x = { [$0] in 1 }"},
    /* contextual words in expressions */
    {"contextual words in expressions", "let x = each Self"},
    {"contextual words in expressions", "let x = each nil"},
    {"contextual words in expressions", "let x = copy Self"},
    {"contextual words in expressions", "let x = _move a"},
    {"contextual words in expressions", "let x = unsafe as Int"},
    {"contextual words in expressions", "guard unsafe else { return }"},
    /* prefix operators */
    {"prefix operators", "let x = !await a"},
    {"prefix operators", "let x = -try a"},
    {"prefix operators", "let x = !try? a"},
    {"prefix operators", "let x = ~await a"},
    {"prefix operators", "let x = a + !await b"},
    {"prefix operators", "if !await a { }"},
    {"prefix operators", "let x = !copy a"},
    {"prefix operators", "let x = -unsafe a"},
    {"prefix operators", "let x = !repeat a"},
    /* double question marks */
    {"double question marks", "let x = a?\?b"},
    {"double question marks", "x = a.b?\?c.d"},
    {"double question marks", "let x = foo()?\?0"},
    {"double question marks", "let x = a!?\?b"},
    {"double question marks", "let x = \"a\"?\?b"},
    {"double question marks", "let x = a?\? b"},
    {"double question marks", "if a?\?b { }"},
    /* argument labels */
    {"argument labels", "foo { 1 } default: { 2 }"},
    {"argument labels", "foo { 1 } inout: { 2 }"},
    {"argument labels", "foo { 1 } $0: { 2 }"},
    {"argument labels", "foo(inout: 1)"},
    {"argument labels", "foo[inout: 1]"},
    {"argument labels", "let x = (inout: 1)"},
    {"argument labels", "foo(inout:)"},
    {"argument labels", "foo($0: 1)"},
    /* operators as values */
    {"operators as values", "let x = (?)"},
    {"operators as values", "f(?)"},
    {"operators as values", "let x = [?]"},
    {"operators as values", "let x = [+]"},
    {"operators as values", "let x = [a, +]"},
    {"operators as values", "let x = [a: +]"},
    {"operators as values", "f(a == +)"},
    {"operators as values", "try ?a"},
    /* arrows in expressions */
    {"arrows in expressions", "let x = (Int) ->"},
    {"arrows in expressions", "let x = (Int) throws"},
    {"arrows in expressions", "let x = (Int) rethrows -> Void"},
    {"arrows in expressions", "let x = a -> try b"},
    {"arrows in expressions", "let x = (some P).self"},
    /* number tokens */
    {"number tokens", "let a = 0XFF"},
    {"number tokens", "let a = 0B01"},
    {"number tokens", "let a = 0O7"},
    {"number tokens", "let a = .5"},
    {"number tokens", "f(.5)"},
    {"number tokens", "let a = b ? .5 : .3"},
    {"number tokens", "let a = . 5"},
    {"number tokens", "let a = [-.5]"},
    {"number tokens", "let a = t.0.1e3"},
    /* identifier tokens */
    {"identifier tokens", "let a = $"},
    {"identifier tokens", "f($)"},
    {"identifier tokens", "let a = $.b"},
    {"identifier tokens", "let a = b.$"},
    {"identifier tokens", "let a = b.$0"},
    {"identifier tokens", "let a = b?.$0()"},
    {"identifier tokens", "let a = .$0"},
    {"identifier tokens", "let a = \\.$0"},
    {"identifier tokens", "f($0: 1)"},
    {"identifier tokens", "let `$a` = 1"},
    {"identifier tokens", "let `a\\b` = 1"},
    {"identifier tokens", "let `∞` = 1"},
    {"identifier tokens", "let `a b` = 1"},
    {"identifier tokens", "let ́a = 1"},
    {"identifier tokens", "switch x { case .$0: b; default: c }"},
    {"identifier tokens", "@Foo($) var a = 1"},
    /* space characters */
    {"space characters", "let a = \"\t\""},
    {"space characters", "let a = \"\\(b)\t\""},
    {"space characters", "let a = 1 "},
    {"space characters", "let a = 1 ​"},
    /* regex literals */
    /* spaces around dots */
    {"spaces around dots", "foo. bar"},
    {"spaces around dots", "foo.\nbar"},
    {"spaces around dots", "self. x = 1"},
    {"spaces around dots", "let a = b./*c*/d"},
    {"spaces around dots", "let a = b.//c\nd"},
    {"spaces around dots", "let a = b?. c"},
    {"spaces around dots", "let a = b!. c"},
    {"spaces around dots", "let a = \\. baz"},
    {"spaces around dots", "let a = \\.\n baz"},
    {"spaces around dots", "let a = \\Foo.bar. baz"},
    {"spaces around dots", "let a: Foo. Bar"},
    {"spaces around dots", "let a: Foo.\nBar"},
    {"spaces around dots", "let a: Foo<Int>. Bar"},
    {"spaces around dots", "switch x { case Foo. a: b; default: c }"},
    {"spaces around dots", "import Foo. Bar"},
    {"spaces around dots", "import Foo .Bar"},
    {"spaces around dots", "extension Foo. Bar {}"},
    {"spaces around dots", "let a = \"\\(b. c)\""},
    {"spaces around dots", "let a = \\Foo.a ?.b"},
    /* type prefixes */
    {"type prefixes", "let a: any any P"},
    {"type prefixes", "let a: some some P"},
    {"type prefixes", "let a: any some P"},
    {"type prefixes", "let a: [any any P]"},
    {"type prefixes", "let a: any repeat P"},
    {"type prefixes", "let a: repeat repeat T"},
    {"type prefixes", "let a: any () -> P"},
    {"type prefixes", "let a: some () -> P"},
    {"type prefixes", "func f() -> P &Q {}"},
    {"type prefixes", "let a: P &Q"},
    {"type prefixes", "func f(x: P &Q) {}"},
    {"type prefixes", "struct S: P &Q {}"},
    {"type prefixes", "let a = b as P &Q"},
    {"type prefixes", "let a: P.Any"},
    {"type prefixes", "let a: (inout: Int, b: Int)"},
    {"type prefixes", "let a: Swift::\nInt"},
    {"type prefixes", "let a = Foo::0"},
    /* types as values */
    {"types as values", "let a = any Any"},
    {"types as values", "let a = any _"},
    {"types as values", "let a = \\.a { 1 }"},
    {"types as values", "f(\\.a { 1 })"},
    /* import paths */
    {"import paths", "import Foo . +"},
    /* strings, directives and conditions */
    {"strings, directives and conditions", "let s = \"\\(,)\""},
    {"strings, directives and conditions", "let s = \"\\(a,,)\""},
    {"strings, directives and conditions", "let s = \"\\(a +\nb)\""},
    {"strings, directives and conditions", "let s = \"\\(foo(a,\nb))\""},
    {"strings, directives and conditions", "let s = \"\\(foo {\nb })\""},
    {"strings, directives and conditions", "let s = \"\\(a // c\n)\""},
    {"strings, directives and conditions", "let s = \"\\(\"\"\"\na\n\"\"\" +\nb)\""},
    {"strings, directives and conditions", "let s = \"\"\"\n\\(\"\\(a\n)\")\n\"\"\""},
    {"strings, directives and conditions", "let s = \"a\tb\""},
    {"strings, directives and conditions", "let s = \"\\(b)a\tb\""},
    {"strings, directives and conditions", "let x = #selector(foo, bar)"},
    {"strings, directives and conditions", "let x = #selector(foo:)"},
    {"strings, directives and conditions", "let x = #selector(getter:)"},
    {"strings, directives and conditions", "let x = #selector(getter: foo, bar)"},
    {"strings, directives and conditions", "let x = #selector(a: foo)"},
    {"strings, directives and conditions", "let x = #selector(foo,)"},
    {"strings, directives and conditions", "let x = #selector(a b)"},
    {"strings, directives and conditions", "let x = #selector(+)"},
    {"strings, directives and conditions", "let x = #selector<A>(a)"},
    {"strings, directives and conditions", "let x = #keyPath(a.)"},
    {"strings, directives and conditions", "let x = #keyPath(a b)"},
    {"strings, directives and conditions", "let x = #keyPath(a, b)"},
    {"strings, directives and conditions", "let x = #keyPath(\"a\")"},
    {"strings, directives and conditions", "let x = #keyPath(a[0])"},
    {"strings, directives and conditions", "let x = #keyPath(a?.b)"},
    {"strings, directives and conditions", "let x = #keyPath(\\A.b)"},
    {"strings, directives and conditions", "let x = #keyPath(.b)"},
    {"strings, directives and conditions", "let x = #keyPath(A.b())"},
    {"strings, directives and conditions", "let x = #keyPath(Foo<Int>.bar)"},
    {"strings, directives and conditions", "let x = #keyPath(class.b)"},
    {"strings, directives and conditions", "let x = #keyPath(a:b)"},
    {"strings, directives and conditions", "let x = #keyPath(a .b)"},
    {"strings, directives and conditions", "let x = #keyPath($0.a)"},
    {"strings, directives and conditions", "while x { break continue }"},
    {"strings, directives and conditions", "while x { break return }"},
    {"strings, directives and conditions", "while x { break nil }"},
    {"strings, directives and conditions", "while x { continue self }"},
    {"strings, directives and conditions", "while x { break in }"},
    {"strings, directives and conditions", "if let a = b, c = d { }"},
    {"strings, directives and conditions", "if case .a = b, (c, _) = d { }"},
    {"strings, directives and conditions", "if #available\n(iOS 13, *) { }"},
    {"strings, directives and conditions", "for (let a, b) in c { }"},
    {"strings, directives and conditions", "for (a, (let b, d)) in c { }"},
    {"strings, directives and conditions", "func f() { #warning(\"a\") }"},
    {"strings, directives and conditions", "#warning(\"a\"); let b = 1"},
    {"strings, directives and conditions", "let a = #warning(\"a\")"},
    {"strings, directives and conditions", "f(#sourceLocation(file: \"a\", line: 1))"},
    {"strings, directives and conditions", "#sourceLocation(file: \"a\", line: 1); let b = 1"},
    {"strings, directives and conditions", "#warning\n(\"a\")"},
    {"strings, directives and conditions", "let a = #imageLiteral"},
    {"strings, directives and conditions", "a #if b\n.c\n#endif"},
    {"strings, directives and conditions", "switch x {\ncase 1: b()\n#if a\ncase 2: b()\n#else\nc()\n#endif\n}"},
    {"strings, directives and conditions", "switch x {\ncase 1: b()\n#if a\nc()\n#else\ncase 2: b()\n#endif\n}"},
    {"strings, directives and conditions", "switch x {\ncase 1: b()\n#if a\ncase 2: b()\n#endif\nc()\n}"},
    /* closures inside conditions */
    {"closures inside conditions", "if let a = h { 1 } { 2 } { 3 }"},
    {"closures inside conditions", "if x { h { 1 } } h { 1 }"},
    /* anonymous arguments in nested declarations */
    {"anonymous arguments in nested declarations", "let a = { x in struct S { }; $0 }"},
    {"anonymous arguments in nested declarations", "let a = { x in var b: Int { 1 }; $0 }"},
    {"anonymous arguments in nested declarations", "let a = { x in func f() { }; $0 }"},
    /* names after @ and # */
    {"names after @ and #", "@`a\\b` struct S {}"},
    {"names after @ and #", "@`+` struct S {}"},
    {"names after @ and #", "@̲a struct S {}"},
    {"names after @ and #", "#̲a"},
    /* payload patterns */
    {"payload patterns", "switch x { case 1 as T (b): break; default: break }"},
    /* attributes that need arguments */
    {"attributes that need arguments", "let a: @convention () -> Void"},
    {"attributes that need arguments", "let a: @convention"},
    {"attributes that need arguments", "let a: @isolated x"},
    {"attributes that need arguments", "let a = { @escaping b in }"},
    {"attributes that need arguments", "let a = { (@unchecked b) in }"},
    /* cheap look-ahead */
    {"cheap look-ahead", "let x = /a[^/]*/"},
    {"cheap look-ahead", "let x = /[ /]/"},
    {"cheap look-ahead", "let x = /a b//c"},
    {"cheap look-ahead", "let x = /[/*a"},
    {"cheap look-ahead", "#if swift(<4) && what(1, 2) + 3\n#endif"},
    {"cheap look-ahead", "#if A || os(iOS) && what + 3\n#endif"},
    {"cheap look-ahead", "#if A && swift(>=99) || B\nlet x = = 1\n#endif"},
    {"cheap look-ahead", "if a { } else if b { } else if { }"},
    {"cheap look-ahead", "if a { } else if b { } else c"},
    {"cheap look-ahead", "let x = { () throws throws -> Int in 1 }"},
    {"cheap look-ahead", "let x = a <b <c <d"},
    {"cheap look-ahead", "let x = a?. b"},
    {"cheap look-ahead", "let x= 1"},
    /* tree_types */
    {"tree_types", "let a: any = nil"},
    {"tree_types", "let u = (D<Int> &).self"},
    {"tree_types", "func f<T: ~>(_ x: T) {}"},
    {"tree_types", "let u = [any P & ]()"},
    {"tree_types", "let u = [[3].count"},
    /* tree_exprs */
    {"tree_exprs", "let u = s[1] { 2"},
    {"tree_exprs", "func f() { try = }"},
    {"tree_exprs", "func f<each T>(_ x: repeat each T) { repeat }"},
    {"tree_exprs", "let u = \\S.f("},
    {"tree_exprs", "let u = \\A.B<C>."},
    {"tree_exprs", "let u = s[1] { 2 } b: 3"},
    /* tree_stmts */
    {"tree_stmts", "switch x { case .a(let y: 1 }"},
    {"tree_stmts", "if case .a(let y)? { }"},
    {"tree_stmts", "if case A.B.c(let y = x { }"},
    {"tree_stmts", "func f() { return\nrepeat { a } }"},
    /* attribute argument spacing */
    {"attribute argument spacing", "struct S { @PD\n(1) var x: Int }"},
    {"attribute argument spacing", "extension A: @PD (P) {}"},
    {"attribute argument spacing", "var x: @PD (Int) { 1 }"},
    {"attribute argument spacing", "(@foo(1 2) Int)"},
    {"attribute argument spacing", "@_unavailableFromAsync() func f() {}"},
    /* attributes split by #if */
    {"attributes split by #if", "struct S {\n@a\n#if FOO\nfunc a() {}\n#endif\n}"},
    {"attributes split by #if", "struct S {\n@a public\n#if FOO\n@b\n#endif\nfunc a() {}\n}"},
    {"attributes split by #if", "public\n#if FOO\nfunc a() {}\n#endif"},
    {"attributes split by #if", "@a\n#if FOO\n@b\n#endif"},
    /* repeated attributes */
    {"repeated attributes", "@const @const let x = 1"},
    {"repeated attributes", "@testable @testable import M"},
    {"repeated attributes", "@globalActor @globalActor struct S {}"},
    {"repeated attributes", "func f(@unknown x: Int) {}"},
    /* actor on two lines */
    {"actor on two lines", "let actor = 1\nactor\nb()"},
    /* operator after a pattern */
    {"operator after a pattern", "switch x { case let a as A(): b() }"},
    {"operator after a pattern", "do {} catch e as A() {}"},
    /* specifiers in types */
    {"specifiers in types", "var x: unsafe Int"},
    {"specifiers in types", "var x: nonisolated Int"},
    {"specifiers in types", "func f(x: some consuming P) {}"},
    {"specifiers in types", "func f(x: A & sending P) {}"},
    {"specifiers in types", "func f(x: A & @a P) {}"},
    {"specifiers in types", "var x: () -> repeat P"},
    {"specifiers in types", "var x: () -> async"},
    {"specifiers in types", "func f() -> async {}"},
    {"specifiers in types", "x = () -> await y"},
    {"specifiers in types", "var x: any P & Q?"},
    /* types as values */
    {"types as values", "x = any P()"},
    {"types as values", "x = any P[a]"},
    {"types as values", "x = (any P~)"},
    {"types as values", "x = @a A()"},
    {"types as values", "x = (any\nB).self"},
    /* spacing around generic arguments */
    {"spacing around generic arguments", "F <T2> = ()"},
    {"spacing around generic arguments", "x = a <b> == c"},
    {"spacing around generic arguments", "x = (1 <Int>)"},
    {"spacing around generic arguments", "x = a()(c:)"},
    {"spacing around generic arguments", "x = $0(c:)"},
    {"spacing around generic arguments", "x = 1(c:)"},
    /* misplaced directives and suffixes */
    {"misplaced directives and suffixes", "#if\nFOO\n#endif"},
    {"misplaced directives and suffixes", "x = ?.a"},
    {"misplaced directives and suffixes", "a ? ?.b : .c"},
    {"misplaced directives and suffixes", "class C { #selector(a) }"},
    {"misplaced directives and suffixes", "@a #file"},
    {"misplaced directives and suffixes", "#available()"},
    {"misplaced directives and suffixes", "f(x!=, y)"},
    {"misplaced directives and suffixes", "var a = 1 {}"},
    {"misplaced directives and suffixes", "infix operator!!"},
    {"misplaced directives and suffixes", "import $0"},
    {"misplaced directives and suffixes", "func f()\n()"},
    {"misplaced directives and suffixes", "@available(iOS 1, break) func f() {}"},
    {"misplaced directives and suffixes", "if #available(iOS 1, break 1, *) {}"},
    /* generic arguments before the next line */
    {"generic arguments before the next line", "x = a <b>\nc()"},
    {"generic arguments before the next line", "x = a <b>\nself.c()"},
    {"generic arguments before the next line", "x = a < b > let y = 1"},
    {"generic arguments before the next line", "x = a <b>\nmacro"},
    /* skipped branch starting with a string */
    {"skipped branch starting with a string", "#if swift(>=99)\n\"\\(x)\" some new syntax\n#endif\nlet = 1"},
    {"skipped branch starting with a string", "#if A\n\"\\(x)\" some new syntax\n#endif"},
    /* attributes before async let */
    {"attributes before async let", "func f() { @a async x = 1 }"},
    {"attributes before async let", "struct S { async x = 1 }"},
    {"attributes before async let", "struct S { async }"},
    /* valid_code */
    {"valid_code", "func f() { @A\n(1) var x: Int }"},
    {"valid_code", "actor\nfoo()"},
    {"valid_code", "let a: isolated let"},
    {"valid_code", "switch a {\ncase 1: package case 2: b\ndefault: c\n}"},
    {"valid_code", "if a.b { } .c"},
    {"valid_code", "if #a { b }"},
    {"valid_code", "guard #a(1) { b } else { return }"},
    {"valid_code", "switch a { case b { c } d: e; default: f }"},
    {"valid_code", "switch a { case (+ b): c; default: d }"},
    {"valid_code", "let a = b? /c(d)e/.f"},
    {"valid_code", "do { a } catch b /c(d)e/ { }"},
    {"valid_code", "let a = /[/]/"},
    {"valid_code", "f(a, /b /)"},
    {"valid_code", "let a = b\n/c/d"},
    /* trees seen by later stages */
    {"trees seen by later stages", "let a = (D<Int> & ).self"},
    {"trees seen by later stages", "let s = \"\\(x, specifier:)\""},
    {"trees seen by later stages", "let s = \"\\(x specifier: 1)\""},
    {"trees seen by later stages", "let s = \"\\(x,, y)\""},
    {"trees seen by later stages", "a &<<= "},
    {"trees seen by later stages", "m .&= ."},
    {"trees seen by later stages", "switch x {\n#if A\nb()\n#endif\ndefault: c()\n}"},
    /* expression patterns that start with try or await */
    {"expression patterns that start with try or await", "func f() { if case try g() { } }"},
    {"expression patterns that start with try or await", "func f() { if case try = k { } }"},
    /* #if around switch cases */
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\nfoo()\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n#if B\nfoo()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n#sourceLocation(file: \"a\", line: 3)\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\n#sourceLocation(file: \"a\", line: 3)\ncase 1: a()\n}"},
    {"#if around switch cases", "switch x {\n#if A\ncase 1: a()\n#endif\n#sourceLocation(file: \"a\", line: 3)\ncase 2: a()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif\n;\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#else\nd()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\nb()\n#else\ncase 2: b()\n#endif\ndefault: c()\n}"},
    {"#if around switch cases", "switch x {\ncase 1: a()\n#if A\ncase 2: b()\n#endif default: c()\n}"},
    {"#if around switch cases", "switch x {\n#line\ncase 1: a()\n}"},
    {"#if around switch cases", "let x = 1\nswitch x {\n#if true\ncase 3:\ncase 1: break\n#endif\ndefault: break\n}"},
    /* names for accessors */
    {"names for accessors", "@objc protocol P { var x: Int { @objc() get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(a b) get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { mutating @objc(getX) get } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get; @objc(setX:) set } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX) get { 1 } } }"},
    {"names for accessors", "@objc protocol P { var x: Int { @objc(getX:y) get } }"},
    /* conditional parts and patterns */
    {"conditional parts and patterns", "infix operator <+>\nif let a = b, x = a <+> b { }"},
    {"conditional parts and patterns", "if let a = b, x = a { }"},
    {"conditional parts and patterns", "if let a = b, (x, y) = a ? b : c { }"},
    {"conditional parts and patterns", "switch x {\n#if A\nfoo()\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1: break\n#if A\n#warning(\"x\")\ncase 2: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\nfoo()\ncase 2: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\n#if A\ncase 2: break\n#else\nfoo()\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1:\nfoo()\n#if A\nbar()\n#else\ncase 2: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1: break\n#if A\n@frozen case 2: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\n#if A\n#if B\ncase 1: break\n#else\nfoo()\n#endif\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\n#sourceLocation(file: \"x\", line: 1)\ncase 1: break\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\n#if A\n#sourceLocation(file: \"x\", line: 1)\ncase 1: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "switch x {\ncase 1: break\n#if A\n#sourceLocation(file: \"x\", line: 1)\ncase 2: break\n#endif\ndefault: break\n}"},
    {"conditional parts and patterns", "let y = a as Int ... 3"},
    {"conditional parts and patterns", "let y = a as Int... + 3"},
    {"conditional parts and patterns", "let y = a as Int..."},
    {"conditional parts and patterns", "let y = (a as Int...)"},
    {"conditional parts and patterns", "let y = f(a as Int..., 3)"},
    {"conditional parts and patterns", "let y = a as? Int... == 3"},
    {"conditional parts and patterns", "switch x {\n#if A\nlet q = 1\n#endif\ndefault: break\n}"},
    /* nested conditional parts */
    {"nested conditional parts", "switch x {\ndefault: c()\ndefault: d()\n}"},
    {"nested conditional parts", "switch x {\n#if A\ncase 4:\ndefault: d()\n#endif\n}"},
    {"nested conditional parts", "switch x {\ncase 1: a()\n#if A\nx.y()\n#elseif B\ndefault: d()\n#endif\n}"},
    {"nested conditional parts", "let v = q\n#if A\n.c()\n#if B\n#endif\n.d()\n#endif"},
    {"nested conditional parts", "let v = q\n#if A\n.c()\n#if B\n#else\n.e()\n#endif\n#endif"},
    {"nested conditional parts", "let v = q\n#if A\n.c()\nfoo()\n#endif"},
    {"nested conditional parts", "let v = q\n#if A\n.c()\n?.d()\n#endif"},
    /* conditional members after a case pattern */
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\ncase .b: b()\n#endif\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase .a\n#if X\nfoo()\n#endif\n: b()\ndefault: c()\n}"},
    {"conditional members after a case pattern", "switch x {\ncase is T\n#if X\n.foo\n#endif\n: b()\ndefault: c()\n}"},
};

static int g_pass, g_fail;

static void check(bool cond, const char *name, const char *detail) {
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("[FAIL] %s: %s\n", name, detail);
    }
}

/* Parse the first `len` bytes of `src` from a buffer of exactly that size, so that a sanitizer
   catches any read past the end. The tree points into the buffer: the caller frees both. */
typedef struct Parsed {
    Arena arena;
    char *buf;
    SourceFile *file;
    ParseResult result;
} Parsed;

static void parse_n(Parsed *out, const char *src, size_t len) {
    memset(out, 0, sizeof(*out));
    arena_init(&out->arena, 64 * 1024);
    out->buf = malloc(len ? len : 1);
    if (!out->buf) abort();
    memcpy(out->buf, src, len);
    out->file = parse_source_file(&out->arena, out->buf, (uint32_t)len, &out->result);
}

static void parsed_free(Parsed *p) {
    arena_free(&p->arena);
    free(p->buf);
}

static void run_table(const Case *cases, size_t count, bool valid) {
    const char *group = "";
    int fails_before = g_fail;
    size_t in_group = 0;
    for (size_t i = 0; i <= count; i++) {
        if (i == count || strcmp(cases[i].group, group) != 0) {
            if (in_group) {
                printf("[%s] %s %s (%zu)\n", g_fail == fails_before ? "PASS" : "FAIL",
                       valid ? "accepts" : "rejects", group, in_group);
            }
            if (i == count) break;
            group = cases[i].group;
            in_group = 0;
            fails_before = g_fail;
        }
        in_group++;
        Parsed p;
        parse_n(&p, cases[i].src, strlen(cases[i].src));
        if (valid) {
            check(p.result.ok && p.result.error_count == 0, cases[i].src,
                  p.result.first_error.msg ? p.result.first_error.msg : "not ok");
        } else {
            check(!p.result.ok && p.result.error_count > 0, cases[i].src, "accepted invalid syntax");
            check(p.result.first_error.msg != NULL, cases[i].src, "error without a message");
        }
        parsed_free(&p);
    }
}

static void run_truncated(const Case *cases, size_t count) {
    size_t runs = 0;
    for (size_t i = 0; i < count; i++) {
        size_t len = strlen(cases[i].src);
        for (size_t n = 0; n < len; n++, runs++) {
            Parsed p;
            parse_n(&p, cases[i].src, n);
            if (!p.file) check(false, cases[i].src, "no tree for truncated input");
            parsed_free(&p);
        }
    }
    printf("[PASS] %zu truncated inputs parsed\n", runs);
}

/* ---- Tree shape ---- */

static const AstPatternBinding *binding(const Parsed *p, uint32_t index) {
    if (index >= p->file->decl_count) return NULL;
    const AstDecl *d = p->file->decls[index];
    if ((d->kind != DECL_LET && d->kind != DECL_VAR) || d->as.var_decl.binding_count == 0) return NULL;
    return &d->as.var_decl.bindings[0];
}

static const AstExpr *init_of(const Parsed *p, uint32_t index) {
    const AstPatternBinding *b = binding(p, index);
    return b ? b->init : NULL;
}

static const AstStmt *first_stmt(const Parsed *p) {
    const AstDecl *d = p->file->decl_count ? p->file->decls[0] : NULL;
    return d && d->kind == DECL_STMT ? d->as.stmt_decl.stmt : NULL;
}

/* The closure passed in `f { ... }`, the first declaration of the file. */
static const AstExpr *trailing_closure(const Parsed *p) {
    const AstStmt *s = first_stmt(p);
    if (!s || s->kind != STMT_EXPR || s->as.expr->kind != EXPR_CALL || s->as.expr->as.call.trailer_count == 0) return NULL;
    const AstExpr *c = s->as.expr->as.call.trailers[0].closure;
    return c->kind == EXPR_CLOSURE ? c : NULL;
}

/* The only declaration in clause `clause` of the `#if` that opens the file. */
static const AstDecl *if_config_decl(const Parsed *p, uint32_t clause) {
    if (p->file->decl_count == 0 || p->file->decls[0]->kind != DECL_IF_CONFIG) return NULL;
    const AstDecl *d = p->file->decls[0];
    if (clause >= d->as.if_config.clause_count) return NULL;
    const AstIfConfigClause *c = &d->as.if_config.clauses[clause];
    if (c->decl_count != 1) return NULL;
    const AstDecl *only = c->decls[0];
    if (only->kind == DECL_STMT && only->as.stmt_decl.stmt->kind == STMT_DECL) only = only->as.stmt_decl.stmt->as.decl;
    return only;
}

#define PARSE_VALID(p, src)                                    \
    parse_n(&(p), (src), strlen(src));                         \
    check((p).result.ok, (src), "tree test source must parse")

static void run_tree_tests(void) {
    Parsed p;
    int fails_before = g_fail;

    PARSE_VALID(p, "let y = copy\nlet z = 2");
    check(p.file->decl_count == 2, "copy at line end", "the next line is a separate declaration");
    check(init_of(&p, 0) && init_of(&p, 0)->kind == EXPR_IDENT, "copy at line end", "is a plain name");
    parsed_free(&p);

    PARSE_VALID(p, "let y = copy z");
    check(init_of(&p, 0) && init_of(&p, 0)->kind == EXPR_COPY, "copy z", "is a copy expression");
    parsed_free(&p);

    PARSE_VALID(p, "let y = x ?.a : .b");
    check(init_of(&p, 0) && init_of(&p, 0)->kind == EXPR_TERNARY, "x ?.a : .b", "is a ternary");
    parsed_free(&p);

    PARSE_VALID(p, "let y = Swift::max");
    const AstExpr *member = init_of(&p, 0);
    check(member && member->kind == EXPR_MEMBER && sv_eq_cstr(member->as.member.member.name, "max") &&
              member->as.member.base->kind == EXPR_IDENT,
          "Swift::max", "is member 'max' of 'Swift'");
    parsed_free(&p);

    PARSE_VALID(p, "let y: Swift::Int");
    const AstPatternBinding *b = binding(&p, 0);
    check(b && b->type && b->type->kind == TYPE_NAMED && sv_eq_cstr(b->type->as.named.name.name, "Int") &&
              b->type->as.named.base && sv_eq_cstr(b->type->as.named.base->as.named.name.name, "Swift"),
          "Swift::Int", "is type 'Int' qualified by 'Swift'");
    parsed_free(&p);

    PARSE_VALID(p, "let a = [String: () -> Int]()");
    const AstExpr *call = init_of(&p, 0);
    check(call && call->kind == EXPR_CALL && call->as.call.callee->kind == EXPR_TYPE &&
              call->as.call.callee->as.type_expr.type->kind == TYPE_DICT,
          "[String: () -> Int]()", "calls a dictionary type");
    parsed_free(&p);

    PARSE_VALID(p, "f { $row in row }");
    const AstExpr *c = trailing_closure(&p);
    check(c && c->as.closure.param_count == 1 && sv_eq_cstr(c->as.closure.params[0].first_name.name, "$row"),
          "{ $row in }", "has one parameter");
    parsed_free(&p);

    PARSE_VALID(p, "f { [prefix, weak self] in prefix }");
    c = trailing_closure(&p);
    check(c && c->as.closure.capture_count == 2 &&
              sv_eq_cstr(c->as.closure.captures[0].name.name, "prefix") && c->as.closure.captures[0].mods == 0 &&
              c->as.closure.captures[1].mods == MOD_WEAK,
          "[prefix, weak self]", "captures 'prefix' by name and self weakly");
    parsed_free(&p);

    PARSE_VALID(p, "switch x { case (1 << 63) - 1: f(); case (1, 2): g(); default: break }");
    const AstStmt *sw = first_stmt(&p);
    check(sw && sw->kind == STMT_SWITCH && sw->as.switch_stmt.case_count == 3 &&
              sw->as.switch_stmt.cases[0].patterns[0]->kind == PAT_EXPR &&
              sw->as.switch_stmt.cases[1].patterns[0]->kind == PAT_TUPLE,
          "parenthesized patterns", "expression and tuple patterns are told apart");
    parsed_free(&p);

    PARSE_VALID(p, "let y = [any P]()");
    call = init_of(&p, 0);
    check(call && call->kind == EXPR_CALL && call->as.call.callee->kind == EXPR_TYPE &&
              call->as.call.callee->as.type_expr.type->kind == TYPE_ARRAY,
          "[any P]()", "calls an array type");
    parsed_free(&p);

    PARSE_VALID(p, "var x: Int { get { y } set(v) { y = v } }");
    b = binding(&p, 0);
    check(b && b->accessor_count == 2 && b->accessors[0].param_name.name.len == 0 &&
              sv_eq_cstr(b->accessors[1].kind, "set") && sv_eq_cstr(b->accessors[1].param_name.name, "v"),
          "set(v)", "records the parameter name");
    parsed_free(&p);

    PARSE_VALID(p, "var x = f { get() }\nvar z = 0 { didSet { g() } }");
    b = binding(&p, 0);
    check(b && b->accessor_count == 0 && b->init->kind == EXPR_CALL && b->init->as.call.trailer_count == 1,
          "f { get() }", "passes a closure");
    b = binding(&p, 1);
    check(b && b->accessor_count == 1 && b->init->kind == EXPR_INT, "0 { didSet { } }", "declares an observer");
    parsed_free(&p);

    PARSE_VALID(p, "if a.contains { $0 } { f() }");
    const AstStmt *cond = first_stmt(&p);
    check(cond && cond->kind == STMT_IF && cond->as.if_stmt.cond_count == 1 &&
              cond->as.if_stmt.conds[0].expr->kind == EXPR_CALL && cond->as.if_stmt.then_count == 1,
          "if a.contains { $0 } { f() }", "has a closure in the condition and a body");
    parsed_free(&p);

    PARSE_VALID(p, "func f() {\n  return\n    g()\n}");
    const AstDecl *fn = p.file->decl_count ? p.file->decls[0] : NULL;
    check(fn && fn->kind == DECL_FUNC && fn->as.func_decl.body_count == 1 &&
              fn->as.func_decl.body[0]->kind == STMT_RETURN && fn->as.func_decl.body[0]->as.expr,
          "return, line break, g()", "returns the value on the next line");
    parsed_free(&p);

    PARSE_VALID(p, "import struct A . B");
    check(p.file->decl_count == 1 && p.file->decls[0]->kind == DECL_IMPORT &&
              sv_eq_cstr(p.file->decls[0]->as.import_decl.path, "A.B"),
          "import struct A . B", "stores the path without spaces");
    parsed_free(&p);

    /* A branch the tree cannot hold must leave a marker, so that nothing is dropped silently. */
    PARSE_VALID(p, "#if compiler(>=99)\nnew syntax ~~ here\n#else\nlet a = 1\n#endif");
    const AstDecl *excluded = if_config_decl(&p, 0), *active = if_config_decl(&p, 1);
    check(excluded && excluded->kind == DECL_MACRO, "excluded version branch", "holds a stand-in");
    check(active && active->kind == DECL_LET, "excluded version branch", "the other branch is parsed");
    parsed_free(&p);

    PARSE_VALID(p, "#if DEBUG\n@objc\n#endif\nfunc f() {}");
    const AstDecl *attrs_only = if_config_decl(&p, 0);
    check(p.file->decl_count == 2 && attrs_only && attrs_only->kind == DECL_MACRO, "attributes in #if",
          "holds a stand-in, followed by the function");
    parsed_free(&p);

    PARSE_VALID(p, "let y: any P?");
    b = binding(&p, 0);
    check(b && b->type && b->type->kind == TYPE_OPTIONAL && b->type->as.unary.inner->kind == TYPE_EXISTENTIAL,
          "any P?", "is an optional of 'any P'");
    parsed_free(&p);

    PARSE_VALID(p, "var a, b: Int");
    const AstDecl *both = p.file->decl_count ? p.file->decls[0] : NULL;
    check(both && both->kind == DECL_VAR && both->as.var_decl.binding_count == 2 &&
              both->as.var_decl.bindings[0].type && both->as.var_decl.bindings[1].type,
          "var a, b: Int", "gives both variables the type");
    parsed_free(&p);

    PARSE_VALID(p, "let y = ~A.B");
    const AstExpr *prefix = init_of(&p, 0);
    check(prefix && prefix->kind == EXPR_PREFIX && prefix->as.op_expr.rhs &&
              prefix->as.op_expr.rhs->kind == EXPR_MEMBER,
          "~A.B", "applies the operator to the member");
    parsed_free(&p);

    PARSE_VALID(p, "switch x { case E.a(let v)?: f(v); default: break }");
    sw = first_stmt(&p);
    const AstPattern *opt = sw && sw->kind == STMT_SWITCH ? sw->as.switch_stmt.cases[0].patterns[0] : NULL;
    const AstPattern *pc = opt && opt->kind == PAT_OPTIONAL ? opt->as.optional.inner : NULL;
    check(pc && pc->kind == PAT_ENUM_CASE && pc->as.enum_case.type &&
              sv_eq_cstr(pc->as.enum_case.type->as.named.name.name, "E") &&
              sv_eq_cstr(pc->as.enum_case.case_name.name, "a"),
          "case E.a(let v)?", "is an optional pattern around case 'a' of 'E'");
    parsed_free(&p);

    PARSE_VALID(p, "try x = y");
    const AstStmt *tried = first_stmt(&p);
    check(tried && tried->kind == STMT_EXPR && tried->as.expr->kind == EXPR_TRY &&
              tried->as.expr->as.try_expr.expr->kind == EXPR_ASSIGN,
          "try x = y", "covers the whole assignment");
    parsed_free(&p);

    PARSE_VALID(p, "let y = a &<<= b + c");
    const AstExpr *shift = init_of(&p, 0);
    check(shift && shift->as.op_expr.rhs && shift->as.op_expr.rhs->kind == EXPR_BINARY &&
              sv_eq_cstr(shift->as.op_expr.rhs->as.op_expr.op, "+"),
          "a &<<= b + c", "assigns the sum");
    parsed_free(&p);

    /* The extra arguments of an interpolation must not turn into text of their own. */
    PARSE_VALID(p, "let y = \"a\\(x, f: 1)b\\(z)\"");
    const AstExpr *interp = init_of(&p, 0);
    const AstExpr *with_label = interp && interp->kind == EXPR_STRING_INTERP && interp->as.interp.part_count == 5
                                    ? interp->as.interp.parts[1] : NULL;
    check(with_label && with_label->kind == EXPR_CALL && with_label->as.call.arg_count == 2 &&
              sv_eq_cstr(with_label->as.call.callee->as.ident.name, "appendInterpolation") &&
              sv_eq_cstr(with_label->as.call.args[1].label, "f") && interp->as.interp.parts[3]->kind == EXPR_IDENT,
          "interpolation with a label", "is one part that keeps its arguments");
    parsed_free(&p);

    PARSE_VALID(p, "switch x {\n#if A\ncase 1: f()\n#endif\ndefault: g()\n}");
    sw = first_stmt(&p);
    check(sw && sw->kind == STMT_SWITCH && sw->as.switch_stmt.case_count == 2 &&
              sw->as.switch_stmt.cases[0].if_config_count == 1 && sw->as.switch_stmt.cases[0].pattern_count == 1 &&
              sw->as.switch_stmt.cases[0].patterns[0]->kind == PAT_ERROR,
          "#if around a case", "is never a case without patterns");
    parsed_free(&p);

    PARSE_VALID(p, "let f: @escaping @Sendable (A, B) -> C");
    b = binding(&p, 0);
    const AstType *ty = b ? b->type : NULL;
    const AstType *fun = ty && ty->kind == TYPE_ATTRIBUTED ? ty->as.attributed.inner : NULL;
    check(fun && fun->kind == TYPE_FUNC && ty->as.attributed.attrs.count == 2 && fun->as.func.param_count == 2 &&
              fun->as.func.params[0]->kind == TYPE_NAMED && fun->as.func.params[1]->kind == TYPE_NAMED,
          "@escaping (A, B) -> C", "is an attributed function type with two parameters");
    parsed_free(&p);

    PARSE_VALID(p, "func f(_ g: sending @escaping () -> Void, _ h: __shared sending T) {}");
    const AstDecl *takes = p.file->decls[0];
    ty = takes->as.func_decl.params[0].type;
    check(ty->kind == TYPE_ATTRIBUTED && ty->as.attributed.specifier_count == 1 &&
              ty->as.attributed.inner->kind == TYPE_FUNC && ty->as.attributed.inner->as.func.param_count == 0,
          "sending @escaping () -> Void", "is a function type without parameters");
    ty = takes->as.func_decl.params[1].type;
    check(ty->kind == TYPE_ATTRIBUTED && ty->as.attributed.specifier_count == 2 &&
              sv_eq_cstr(ty->as.attributed.specifiers[0], "__shared") &&
              sv_eq_cstr(ty->as.attributed.specifiers[1], "sending") &&
              sv_eq_cstr(ty->as.attributed.specifier, "__shared"),
          "__shared sending T", "keeps both specifiers");
    parsed_free(&p);

    PARSE_VALID(p, "let t: (Int, (repeat each T)), u: (Int), v: (repeat each T)");
    const AstDecl *packs = p.file->decls[0];
    ty = packs->as.var_decl.bindings[0].type;
    check(ty->kind == TYPE_TUPLE && ty->as.tuple.elem_count == 2 && ty->as.tuple.elems[1].type->kind == TYPE_TUPLE &&
              ty->as.tuple.elems[1].type->as.tuple.elem_count == 1 &&
              ty->as.tuple.elems[1].type->as.tuple.elems[0].type->kind == TYPE_PACK_EXPANSION,
          "(Int, (repeat each T))", "holds a tuple of the pack");
    check(packs->as.var_decl.bindings[1].type->kind == TYPE_NAMED, "(Int)", "is Int");
    check(packs->as.var_decl.bindings[2].type->kind == TYPE_TUPLE, "(repeat each T)", "is a tuple");
    parsed_free(&p);

    PARSE_VALID(p, "func f<let N: Int, each T: P>() -> <U: Q where U.A == Int> U { g() }");
    const AstDecl *gen = p.file->decls[0];
    const AstGenericClause *gc = &gen->as.func_decl.generics, *rc = &gen->as.func_decl.ret_generics;
    check(gc->param_count == 2 && gc->params[0].is_value && !gc->params[0].is_pack && !gc->params[1].is_value &&
              gc->params[1].is_pack && gc->where.req_count == 0,
          "<let N: Int, each T: P>", "marks the value and the pack");
    check(rc->param_count == 1 && sv_eq_cstr(rc->params[0].name.name, "U") && rc->where.req_count == 1 &&
              rc->where.reqs[0].kind == REQ_SAME_TYPE,
          "-> <U: Q where U.A == Int> U", "keeps the names of the result and their requirements");
    parsed_free(&p);

    PARSE_VALID(p, "let a: `My Kit`::T.Kit::V<X> = Kit::f + b.Kit::c + .Kit::d + e\nswitch x { case Kit::E.Kit::a: break; default: break }");
    b = binding(&p, 0);
    ty = b ? b->type : NULL;
    check(ty && ty->kind == TYPE_NAMED && sv_eq_cstr(ty->as.named.name.module, "Kit") &&
              sv_eq_cstr(ty->as.named.base->as.named.name.module, "My Kit") &&
              sv_eq_cstr(ty->as.named.base->as.named.base->as.named.name.name, "My Kit") &&
              ty->as.named.base->as.named.base->as.named.name.module.len == 0,
          "Kit::T.Kit::V", "keeps the module of both names");
    const AstExpr *sum = init_of(&p, 0); /* ((Kit::f + b.Kit::c) + .Kit::d) + e, or not yet grouped */
    uint32_t selected = 0;
    while (sum && sum->kind == EXPR_BINARY) {
        const AstExpr *side[2] = {sum->as.op_expr.lhs, sum->as.op_expr.rhs};
        for (int i = 0; i < 2; i++) {
            if (side[i]->kind == EXPR_MEMBER) selected += sv_eq_cstr(side[i]->as.member.member.module, "Kit");
            if (side[i]->kind == EXPR_IMPLICIT_MEMBER) selected += sv_eq_cstr(side[i]->as.ident.module, "Kit");
            if (side[i]->kind == EXPR_IDENT) selected += side[i]->as.ident.module.len > 0 ? 100 : 0;
        }
        sum = side[0]->kind == EXPR_BINARY ? side[0] : side[1];
    }
    check(selected == 3, "Kit::f + b.Kit::c + .Kit::d + e", "keeps the module of three names");
    const AstDecl *second = p.file->decl_count > 1 ? p.file->decls[1] : NULL;
    sw = second && second->kind == DECL_STMT ? second->as.stmt_decl.stmt : NULL;
    const AstPattern *mod_case = sw && sw->kind == STMT_SWITCH ? sw->as.switch_stmt.cases[0].patterns[0] : NULL;
    if (mod_case && mod_case->kind == PAT_ENUM_CASE) {
        check(sv_eq_cstr(mod_case->as.enum_case.case_name.module, "Kit"), "case Kit::E.Kit::a", "keeps the module");
    } else {
        check(mod_case && mod_case->kind == PAT_EXPR &&
                  sv_eq_cstr(mod_case->as.expr_pat.expr->as.member.member.module, "Kit"),
              "case Kit::E.Kit::a", "keeps the module");
    }
    parsed_free(&p);

    PARSE_VALID(p, "switch x { case let (a, _) as (Int, Int): break; case .some(let b) as Int?: break; case is Int: break; default: break }");
    sw = first_stmt(&p);
    if (sw && sw->kind == STMT_SWITCH && sw->as.switch_stmt.case_count == 4) {
        const AstPattern *cast = sw->as.switch_stmt.cases[0].patterns[0];
        if (cast->kind == PAT_VALUE_BINDING) cast = cast->as.binding.inner;
        check(cast->kind == PAT_IS && cast->as.is_pat.type && cast->as.is_pat.sub && cast->as.is_pat.sub->kind == PAT_TUPLE,
              "case let (a, _) as (Int, Int)", "keeps the tuple in front of `as`");
        cast = sw->as.switch_stmt.cases[1].patterns[0];
        check(cast->kind == PAT_IS && cast->as.is_pat.sub && cast->as.is_pat.sub->kind == PAT_ENUM_CASE,
              "case .some(let b) as Int?", "keeps the case in front of `as`");
        cast = sw->as.switch_stmt.cases[2].patterns[0];
        check(cast->kind == PAT_IS && !cast->as.is_pat.sub, "case is Int", "has nothing in front");
    } else {
        check(false, "switch with casts", "has four cases");
    }
    parsed_free(&p);

    PARSE_VALID(p, "func f() -> Int {\n  if x { }\n}\nvar a: Int {\n  1\n  }\nvar b: Int { get { 1\n }\n}\n"
                   "let c = { () -> Int in\n   }\nprotocol P { func g() }\nstruct S { subscript(i: Int) -> Int { 1\n    } }");
    const AstDecl *const *all = (const AstDecl *const *)p.file->decls;
    if (p.file->decl_count == 6) {
        const AstDecl *sub = all[5]->as.type_decl.members[0];
        check(all[0]->as.func_decl.body_end.line == 3 && all[0]->as.func_decl.body_end.col == 1, "func f", "ends at its brace");
        check(all[1]->as.var_decl.bindings[0].accessors[0].body_end.line == 6 &&
                  all[1]->as.var_decl.bindings[0].accessors[0].body_end.col == 3, "var a", "ends at its brace");
        check(all[2]->as.var_decl.bindings[0].accessors[0].body_end.line == 8, "var b { get }", "ends at the brace of get");
        check(all[3]->as.var_decl.bindings[0].init->as.closure.body_end.line == 11, "let c", "ends at the brace of the closure");
        check(all[4]->as.type_decl.members[0]->as.func_decl.body_end.line == 0, "func g()", "has no brace");
        check(sub->kind == DECL_SUBSCRIPT && sub->as.func_decl.body_end.line == 14, "subscript", "ends at its brace");
    } else {
        check(false, "bodies", "are six declarations");
    }
    parsed_free(&p);

    PARSE_VALID(p, "let a: @Sendable (_ n: Int, String...) -> Void\nlet b: (Int) -> Void\nlet c: (inout P & Q) -> Void\nlet d: any P & Q");
    b = binding(&p, 0);
    ty = b ? b->type : NULL;
    const AstType *listed = ty && ty->kind == TYPE_ATTRIBUTED ? ty->as.attributed.inner : NULL;
    check(listed && listed->kind == TYPE_FUNC && listed->as.func.param_count == 2 && listed->as.func.labels &&
              sv_eq_cstr(listed->as.func.labels[0], "n") && !listed->as.func.params[0]->is_variadic &&
              listed->as.func.labels[1].len == 0 && listed->as.func.params[1]->is_variadic,
          "(_ n: Int, String...) -> Void", "keeps the name and the dots");
    const AstPatternBinding *other = p.file->decl_count > 1 ? &p.file->decls[1]->as.var_decl.bindings[0] : NULL;
    check(other && other->type->kind == TYPE_FUNC && !other->type->as.func.labels, "(Int) -> Void", "has no names");
    other = p.file->decl_count > 2 ? &p.file->decls[2]->as.var_decl.bindings[0] : NULL;
    ty = other && other->type->kind == TYPE_FUNC ? other->type->as.func.params[0] : NULL;
    check(ty && ty->kind == TYPE_ATTRIBUTED && sv_eq_cstr(ty->as.attributed.specifier, "inout") &&
              ty->as.attributed.inner->kind == TYPE_COMPOSITION && ty->as.attributed.inner->as.comp.type_count == 2 &&
              ty->as.attributed.inner->as.comp.types[0]->kind == TYPE_NAMED,
          "inout P & Q", "is `inout` of the composition");
    other = p.file->decl_count > 3 ? &p.file->decls[3]->as.var_decl.bindings[0] : NULL;
    check(other && other->type->kind == TYPE_EXISTENTIAL && other->type->as.unary.inner->kind == TYPE_COMPOSITION,
          "any P & Q", "is `any` of the composition");
    parsed_free(&p);

    PARSE_VALID(p, "let a = ((@Sendable () -> Void)?).none");
    const AstExpr *none = init_of(&p, 0);
    check(none && none->kind == EXPR_MEMBER && none->as.member.base->kind == EXPR_TYPE,
          "((@Sendable () -> Void)?).none", "is a member of a type");
    parsed_free(&p);

    PARSE_VALID(p, "let a: Kit::T\nlet b: Kit.Kit::T = Kit::f\nlet c = Kit.Kit::f");
    const AstPatternBinding *two = p.file->decl_count > 1 ? &p.file->decls[1]->as.var_decl.bindings[0] : NULL;
    b = binding(&p, 0);
    check(b && b->type->as.named.base->as.named.name.is_module && two && !two->type->as.named.base->as.named.name.is_module,
          "Kit::T, Kit.Kit::T", "tells a module from a type with its name");
    const AstExpr *three = init_of(&p, 2);
    check(two && two->init->as.member.base->as.ident.is_module && three && !three->as.member.base->as.ident.is_module,
          "Kit::f, Kit.Kit::f", "tells a module from a value with its name");
    parsed_free(&p);

    PARSE_VALID(p, "func f(isolated _ a: A, sending b c: @Sendable () -> Void, _ d: isolated A) {}\n"
                   "let g = { (isolated _ a: A) in a }\nenum E { case a(@Sendable () -> Void, b: Int) }");
    const AstDecl *isolates = p.file->decl_count > 0 ? p.file->decls[0] : NULL;
    const AstParam *ps = isolates && isolates->as.func_decl.param_count == 3 ? isolates->as.func_decl.params : NULL;
    check(ps && ps[0].type->kind == TYPE_ATTRIBUTED && sv_eq_cstr(ps[0].type->as.attributed.specifier, "isolated") &&
              sv_eq_cstr(ps[0].label, "_") && sv_eq_cstr(ps[0].name.name, "a"),
          "isolated _ a: A", "is `_ a: isolated A`");
    check(ps && ps[1].type->kind == TYPE_ATTRIBUTED && ps[1].type->as.attributed.attrs.count == 1 &&
              ps[1].type->as.attributed.specifier_count == 1 &&
              sv_eq_cstr(ps[1].type->as.attributed.specifiers[0], "sending") &&
              ps[1].type->as.attributed.inner->kind == TYPE_FUNC,
          "sending b c: @Sendable () -> Void", "keeps the attribute and the specifier");
    const AstExpr *closure = init_of(&p, 1);
    check(closure && closure->as.closure.param_count == 1 &&
              closure->as.closure.params[0].type->kind == TYPE_ATTRIBUTED &&
              sv_eq_cstr(closure->as.closure.params[0].type->as.attributed.specifier, "isolated"),
          "{ (isolated _ a: A) in a }", "keeps the specifier");
    const AstDecl *payload = p.file->decl_count > 2 ? p.file->decls[2]->as.type_decl.members[0] : NULL;
    const AstParam *held = payload ? payload->as.enum_case.elems[0].assoc_params : NULL;
    check(held && held[0].attrs.count == 0 && held[0].type->kind == TYPE_ATTRIBUTED &&
              held[0].type->as.attributed.inner->kind == TYPE_FUNC && sv_eq_cstr(held[1].label, "b"),
          "case a(@Sendable () -> Void, b: Int)", "has the attribute around the type");
    parsed_free(&p);

    /* Bare regex literals are always read here, unlike in the language mode that judged the tables above. */
    static const char *const regexes[] = {"let r = try? /re/", "let r = /a[^x]*/", "let r = /a b\\ /",
                                          "let r = f(/a/, /b/)", "let r = x / y / z", "let r = xs.map { /x y/ }"};
    for (size_t i = 0; i < COUNT(regexes); i++) {
        PARSE_VALID(p, regexes[i]);
        parsed_free(&p);
    }
    parse_n(&p, "let r = /[/]/", 13);
    check(!p.result.ok, "/[/]/", "the first '/' ends a regex, also inside brackets");
    parsed_free(&p);

    /* Named-capture bare regex literals work in both language mode 6 and mode 5, without affecting division/comments. */
    static const char *const named_mode5_ok[] = {
        "let r = /(?'name'[a-z]+)/",
        "let r = /(?<name>[a-z]+)/",
        "let r = /(?P<name>[a-z]+)/",
        "let r = /(?'open'<[^>]*?)tag(?'close'[^<]*?>)/",
        "let r = /pre(?<digits>\\d+)post/",
        "let r = /(?<\xC3\xA9>a)/",
        "let r = !/(?'flag'a)/.isEmpty",
        "let r = /(?'name'a)/ // trailing comment",
        "let x = a / b",
        "let x = a / (b + c) / d",
        "let x = a / b // (?'not_regex'x)/",
        "let x = a /* (?'not_regex'x)/ */ + b",
        "let x = a / b; let r = /(?'name'x)/",
        "let x = /y/ + /(?'name'z)/",
    };
    for (size_t i = 0; i < COUNT(named_mode5_ok); i++) {
        Arena a;
        arena_init(&a, 4096);
        ParseResult res;
        uint32_t len = (uint32_t)strlen(named_mode5_ok[i]);
        SourceFile *sf = parse_source_file_5(&a, named_mode5_ok[i], len, NULL, &res);
        check(sf && res.ok, named_mode5_ok[i], "mode 5 named-capture regex or division failed");
        arena_free(&a);
    }
    static const char *const named_mode5_no_regex[] = {
        "let r = /plain/",
        "let r = /(?'1'a)/",
        "let r = a / (?'name'b)/",
        "let x = a / b",
        "let x = a / (b + c) / d",
        "let x = a / b // (?'not_regex'x)/",
        "let x = a /* (?'not_regex'x)/ */ + b",
    };
    for (size_t i = 0; i < COUNT(named_mode5_no_regex); i++) {
        Lexer lx;
        lexer_init(&lx, named_mode5_no_regex[i], (uint32_t)strlen(named_mode5_no_regex[i]));
        lx.slash_is_operator = true;
        bool saw_regex = false;
        for (Token tk = lexer_next(&lx); tk.kind != TOK_EOF; tk = lexer_next(&lx))
            if (tk.kind == TOK_REGEX) saw_regex = true;
        check(!saw_regex, named_mode5_no_regex[i], "mode 5 unexpectedly lexed bare slash as regex");
    }
    static const char *const named_mode5_bad[] = {
        "let r = /(?'1'a)/",
        "let r = /(?'name'abc",
        "let r = a / (?'name'b)/",
    };
    for (size_t i = 0; i < COUNT(named_mode5_bad); i++) {
        Arena a;
        arena_init(&a, 4096);
        ParseResult res;
        uint32_t len = (uint32_t)strlen(named_mode5_bad[i]);
        (void)parse_source_file_5(&a, named_mode5_bad[i], len, NULL, &res);
        check(!res.ok, named_mode5_bad[i], "mode 5 accepted invalid bare regex");
        arena_free(&a);
    }
    static const char *const named_mode6_ok[] = {
        "let r = /(?'name'[a-z]+)/",
        "let r = /(?<name>[a-z]+)/",
        "let r = /(?P<name>[a-z]+)/",
    };
    for (size_t i = 0; i < COUNT(named_mode6_ok); i++) {
        PARSE_VALID(p, named_mode6_ok[i]);
        parsed_free(&p);
    }

    printf("[%s] tree shape\n", g_fail == fails_before ? "PASS" : "FAIL");
}

/* ---- Operator precedence ---- */

typedef struct Text { char buf[1024]; size_t len; } Text;

static void put(Text *t, StrView s) {
    size_t n = s.len < sizeof(t->buf) - 1 - t->len ? s.len : sizeof(t->buf) - 1 - t->len;
    memcpy(t->buf + t->len, s.ptr, n);
    t->len += n;
    t->buf[t->len] = '\0';
}

/* Write `e` with every grouping in parentheses, and `!` before an operator with a `fold_error`. */
static void show(Text *t, const AstExpr *e) {
    StrView op = sv_from_cstr(e->kind == EXPR_TERNARY ? "?" : e->kind == EXPR_CAST ? "as" : "");
    const AstExpr *lhs = NULL, *rhs = NULL;
    switch (e->kind) {
        case EXPR_IDENT: put(t, e->as.ident.name); return;
        case EXPR_INT: put(t, e->as.lit); return;
        case EXPR_BINARY: case EXPR_ASSIGN:
            op = e->as.op_expr.op; lhs = e->as.op_expr.lhs; rhs = e->as.op_expr.rhs; break;
        case EXPR_TERNARY: lhs = e->as.ternary.cond; rhs = e->as.ternary.else_expr; break;
        case EXPR_CAST: lhs = e->as.cast.expr; break;
        case EXPR_TRY: put(t, sv_from_cstr("try ")); show(t, e->as.try_expr.expr); return;
        case EXPR_AWAIT: put(t, sv_from_cstr("await ")); show(t, e->as.unary.inner); return;
        case EXPR_UNSAFE: put(t, sv_from_cstr("unsafe ")); show(t, e->as.unary.inner); return;
        default: put(t, sv_from_cstr("<?>")); return;
    }
    put(t, sv_from_cstr("("));
    show(t, lhs);
    put(t, sv_from_cstr(e->fold_error ? " !" : " "));
    put(t, op);
    put(t, sv_from_cstr(" "));
    if (e->kind == EXPR_TERNARY) {
        show(t, e->as.ternary.then_expr);
        put(t, sv_from_cstr(" : "));
    }
    if (rhs) show(t, rhs);
    else put(t, sv_from_cstr("T"));
    put(t, sv_from_cstr(")"));
}

static void check_shape(const Parsed *p, const char *name, const char *expected) {
    const AstDecl *last = p->file->decl_count ? p->file->decls[p->file->decl_count - 1] : NULL;
    const AstStmt *s = last && last->kind == DECL_STMT ? last->as.stmt_decl.stmt : NULL;
    Text t = {0};
    if (s && s->kind == STMT_EXPR) show(&t, s->as.expr);
    if (strcmp(t.buf, expected) != 0) printf("  got      %s\n  expected %s\n", t.buf, expected);
    check(p->result.ok && strcmp(t.buf, expected) == 0, name, "groups its operators wrongly");
}

#define PIPE "precedencegroup Pipe { associativity: left higherThan: AssignmentPrecedence lowerThan: TernaryPrecedence }\n" \
             "infix operator |> : Pipe\n"
#define POWER "precedencegroup Power { associativity: right higherThan: MultiplicationPrecedence }\n" \
              "infix operator ** : Power\n"

static void run_operator_tests(void) {
    static const struct { const char *src, *shape; } cases[] = {
        /* standard operators */
        {"x = a ?? b ?? c || d && e == f + g * h << i", "(x = ((a ?? (b ?? c)) || (d && (e == (f + (g * (h << i)))))))"},
        {"a - b - c", "((a - b) - c)"},
        {"x = c ? a : d ? e : f", "(x = (c ? a : (d ? e : f)))"},
        {"a + b as T == c", "(((a + b) as T) == c)"},
        {"a < b < c", "((a !< b) < c)"},
        {"a << b << c", "((a !<< b) << c)"},
        {"a ..< b ... c", "((a !..< b) ... c)"},
        {"a == b && c == d", "((a == b) && (c == d))"},
        {"a as T as T", "((a as T) as T)"},
        /* an operator without a group is looser than all but the ternary, and unrelated to the rest */
        {"infix operator <+>\nx = a <+> b", "(x = (a <+> b))"},
        {"infix operator <+>\nc ? a <+> b : d <+> e", "(c ? (a <+> b) : (d <+> e))"},
        {"infix operator <+>\na <+> b <+> c", "((a !<+> b) <+> c)"},
        {"infix operator <+>\na <+> b + c", "((a !<+> b) + c)"},
        {"infix operator <+>\na + b <+> c", "((a !+ b) <+> c)"},
        {"infix operator <+>\na <+> b as T", "((a !<+> b) as T)"},
        /* declared groups, before and after their use */
        {POWER "a * b ** c ** d + e", "((a * (b ** (c ** d))) + e)"},
        {PIPE "x = a |> b + c |> d", "(x = ((a |> (b + c)) |> d))"},
        {PIPE "x = a |> c ? b : d", "(x = (a |> (c ? b : d)))"},
        {PIPE POWER "a |> b ** c", "(a |> (b ** c))"},
        {"infix operator +++ : AdditionPrecedence\na +++ b * c +++ d - e", "(((a +++ (b * c)) +++ d) - e)"},
        {"infix operator <- : AssignmentPrecedence\nx <- c ? a : b", "(x <- (c ? a : b))"},
        {"precedencegroup Mid { higherThan: AdditionPrecedence lowerThan: MultiplicationPrecedence }\n"
         "infix operator <> : Mid\na + b <> c * d", "(a + (b <> (c * d)))"},
        {"precedencegroup Low { lowerThan: AssignmentPrecedence }\ninfix operator <~ : Low\ntry a <~ x = b",
         "try (a <~ (x = b))"},
        {"precedencegroup A { higherThan: B }\nprecedencegroup B { higherThan: AdditionPrecedence }\n"
         "infix operator <| : A\ninfix operator |> : B\na |> b <| c + d", "((a |> (b <| c)) + d)"},
        /* a relation that is not declared is an error only between neighbours */
        {"precedencegroup G { higherThan: AdditionPrecedence }\ninfix operator <> : G\na <> b + c <> d",
         "((a <> b) + (c <> d))"},
        {"precedencegroup G { higherThan: AdditionPrecedence }\ninfix operator <> : G\na <> b * c", "((a !<> b) * c)"},
        {"precedencegroup G { lowerThan: AdditionPrecedence }\ninfix operator <> : G\nx = a <> b + c",
         "((x != a) <> (b + c))"},
        /* a declaration in the file hides the standard one */
        {"infix operator + : MultiplicationPrecedence\na * b + c", "((a * b) + c)"},
        {"precedencegroup AdditionPrecedence { associativity: right }\ninfix operator <> : AdditionPrecedence\n"
         "a <> b <> c", "(a <> (b <> c))"},
        /* nothing is known about these */
        {"x = a <+> b", "(x = (a <+> b))"},
        {"a <+> b + c", "((a !<+> b) + c)"},
        {"infix operator <+> : Elsewhere\na + b <+> c", "((a !+ b) <+> c)"},
        {"precedencegroup A { higherThan: B }\nprecedencegroup B { higherThan: A }\ninfix operator <> : A\na <> b <> c",
         "((a !<> b) <> c)"},
        {"#if X\ninfix operator <> : AdditionPrecedence\n#else\ninfix operator <> : ComparisonPrecedence\n#endif\na <> b * c",
         "((a !<> b) * c)"},
        {"#if X\ninfix operator <> : AdditionPrecedence\n#else\ninfix operator <> : AdditionPrecedence\n#endif\na <> b * c",
         "(a <> (b * c))"},
        /* the word covers what follows it; to the right of an operator it is only allowed after an assignment */
        {"try a + b * c", "try (a + (b * c))"},
        {"x = try await a + b", "(x = try await (a + b))"},
        {"x += try a ?? b", "(x += try (a ?? b))"},
        {"a + try b", "(a !+ try b)"},
        {"a + unsafe b * c", "(a !+ unsafe (b * c))"},
        {"c ? try a : try b + d", "(c ? try a : try (b + d))"},
        {"try a as T == b", "try ((a as T) == b)"},
        {"precedencegroup G { associativity: left lowerThan: AssignmentPrecedence }\ninfix operator <> : G\nx = try a <> b",
         "((x != try a) <> b)"},
        {"precedencegroup G { higherThan: AssignmentPrecedence assignment: true }\ninfix operator <> : G\na <> try b",
         "(a <> try b)"},
        {"precedencegroup G { higherThan: AssignmentPrecedence }\ninfix operator <> : G\na <> try b", "(a !<> try b)"},
        /* groups that contradict each other or themselves */
        {"precedencegroup A { associativity: left higherThan: A }\ninfix operator <> : A\na <> b <> c", "((a !<> b) <> c)"},
        {"precedencegroup A { associativity: left }\nprecedencegroup A { associativity: right }\n"
         "infix operator <> : A\na <> b <> c", "((a !<> b) <> c)"},
        {"precedencegroup A { associativity: left }\nprecedencegroup A { /* same */ associativity: left }\n"
         "infix operator <> : A\na <> b <> c", "((a <> b) <> c)"},
        /* `higherThan` leads down and `lowerThan` up, but not one after the other */
        {"precedencegroup A { higherThan: MultiplicationPrecedence }\nprecedencegroup B { lowerThan: AdditionPrecedence }\n"
         "infix operator <> : A\ninfix operator ** : B\na ** b <> c", "(a ** (b <> c))"},
        {"precedencegroup A { higherThan: AdditionPrecedence }\ninfix operator <> : A\na <> b << c", "((a !<> b) << c)"},
        /* what the version excludes is not declared */
        {"#if compiler(>=99)\ninfix operator <> : ComparisonPrecedence\n#else\ninfix operator <> : AdditionPrecedence\n"
         "#endif\na <> b * c <> d", "((a <> (b * c)) <> d)"},
        {"#if swift(>=2)\n#if compiler(<3)\ninfix operator <> : ComparisonPrecedence\n#endif\n"
         "infix operator <> : AdditionPrecedence\n#endif\na <> b <> c", "((a <> b) <> c)"},
        /* a declared group also applies to the operators of the language */
        {"precedencegroup CastingPrecedence { higherThan: MultiplicationPrecedence }\na * b as T", "(a * (b as T))"},
        {"precedencegroup TernaryPrecedence { associativity: right higherThan: AdditionPrecedence }\nc ? a : b + d",
         "((c ? a : b) + d)"},
        {"precedencegroup DefaultPrecedence { higherThan: AdditionPrecedence }\ninfix operator <>\na + b <> c",
         "(a + (b <> c))"},
        /* neither text nor comments declare anything */
        {"/* infix operator + : MultiplicationPrecedence */\na * b + c", "((a * b) + c)"},
    };
    int fails_before = g_fail;
    for (size_t i = 0; i < COUNT(cases); i++) {
        Parsed p;
        parse_n(&p, cases[i].src, strlen(cases[i].src));
        check_shape(&p, cases[i].src, cases[i].shape);
        parsed_free(&p);
    }

    /* Every operator of the standard library, between one that binds more loosely and one that binds tighter */
    static const struct { const char *ops, *looser, *tighter; } standard[] = {
        {"= += -= *= /= %= &= |= ^= <<= >>= &+= &-= &*= &<<= &>>= .&= .|= .^=", NULL, "||"},
        {"|| .| .^", "=", "&&"}, {"&& .&", "||", "=="},
        {"== != < > <= >= === !== ~= .== .!= .< .> .<= .>=", "&&", "??"},
        {"??", "==", "..."}, {"... ..<", "??", "+"}, {"+ - | ^ &+ &-", "...", "*"},
        {"* / % & &* &/ &%", "+", "<<"}, {"<< >> &<< &>>", "*", NULL}, {"~>", "=", NULL},
    };
    Parsed p;
    for (size_t i = 0; i < COUNT(standard); i++) {
        char ops[128], src[64], want[64];
        snprintf(ops, sizeof(ops), "%s", standard[i].ops);
        for (const char *op = strtok(ops, " "); op; op = strtok(NULL, " ")) {
            for (int side = 0; side < 2; side++) {
                const char *other = side ? standard[i].tighter : standard[i].looser;
                if (!other) continue;
                snprintf(src, sizeof(src), side ? "a %s b %s c" : "a %2$s b %1$s c", op, other);
                snprintf(want, sizeof(want), side ? "(a %s (b %s c))" : "(a %2$s (b %1$s c))", op, other);
                parse_n(&p, src, strlen(src));
                check_shape(&p, src, want);
                parsed_free(&p);
            }
        }
    }

    /* More operators than fit in the smallest table */
    char many[2048] = "a", shape[512] = "a", decls[1024] = "";
    size_t n = 1, m = 0;
    for (int i = 0; i < 40; i++) {
        char op[8] = "<";
        for (int bit = 0; bit < 6; bit++) op[bit + 1] = (i >> bit) & 1 ? '+' : '*';
        m += (size_t)snprintf(decls + m, sizeof(decls) - m, "infix operator %.7s\n", op);
        if (i == 39) {
            snprintf(many + n, sizeof(many) - n, " = b %.7s c", op);
            snprintf(shape, sizeof(shape), "(a = (b %.7s c))", op);
        }
    }
    char whole[4096];
    snprintf(whole, sizeof(whole), "%s%s", decls, many);
    parse_n(&p, whole, strlen(whole));
    check_shape(&p, "40 operators", shape);
    parsed_free(&p);

    static const struct { const char *src, *message; uint32_t col; } problems[] = {
        {"a < b < c", "adjacent operators are in non-associative precedence group", 3},
        {"a <+> b + c", "the precedence of an operator next to another one is not known: it is not declared here, or not clearly", 3},
        {"a + try b", "'try', 'await' and 'unsafe' cannot appear to the right of a non-assignment operator", 3},
    };
    for (size_t i = 0; i < COUNT(problems); i++) {
        PARSE_VALID(p, problems[i].src);
        const AstStmt *s = first_stmt(&p);
        const AstExpr *e = s && s->kind == STMT_EXPR ? s->as.expr : NULL;
        while (e && e->kind == EXPR_BINARY && !e->fold_error) e = e->as.op_expr.lhs;
        check(e && e->fold_error && strcmp(e->fold_error, problems[i].message) == 0 && e->loc.col == problems[i].col,
              problems[i].src, "says what is wrong, at the operator");
        parsed_free(&p);
    }

    /* A `=` ends a pattern, but no other operator does. */
    PARSE_VALID(p, "infix operator <>\nif case a <> b += c = z { }");
    const AstStmt *cond = p.file->decl_count == 2 ? p.file->decls[1]->as.stmt_decl.stmt : NULL;
    Text pattern = {0};
    if (cond && cond->kind == STMT_IF && cond->as.if_stmt.cond_count == 1) {
        const AstPattern *pat = cond->as.if_stmt.conds[0].pattern;
        if (pat && pat->kind == PAT_EXPR) show(&pattern, pat->as.expr_pat.expr);
    }
    check(strcmp(pattern.buf, "((a <> b) += c)") == 0, "if case a <> b += c = z", "has the whole pattern");
    parsed_free(&p);

    /* Uses may precede declarations, also those in another file. */
    PARSE_VALID(p, "let y = a ** b ** c\n" POWER);
    const AstExpr *power = init_of(&p, 0);
    check(power && !power->fold_error && power->as.op_expr.rhs->kind == EXPR_BINARY, "use before declaration",
          "is right associative");
    const AstDecl *group = p.file->decl_count == 3 ? p.file->decls[1] : NULL;
    check(group && group->kind == DECL_PRECEDENCEGROUP &&
              sv_eq_cstr(group->as.precedence_decl.associativity, "right") &&
              group->as.precedence_decl.higher_count == 1 && group->as.precedence_decl.lower_count == 0 &&
              !group->as.precedence_decl.is_assignment &&
              sv_eq_cstr(group->as.precedence_decl.higher_than[0], "MultiplicationPrecedence"),
          "precedencegroup", "keeps its attributes");
    parsed_free(&p);

    static const char use[] = "a * b ** c ** d";
    const StrView module[] = {sv_make(use, sizeof(use) - 1), sv_from_cstr("infix operator ** : Power"),
                              sv_from_cstr("precedencegroup Power { associativity: right higherThan: MultiplicationPrecedence }")};
    memset(&p, 0, sizeof(p));
    arena_init(&p.arena, 64 * 1024);
    p.file = parse_source_file_with(&p.arena, use, sizeof(use) - 1, parse_operator_table(&p.arena, module, 3), &p.result);
    check_shape(&p, "operator from another file", "(a * (b ** (c ** d)))");
    check(parse_operator_table(&p.arena, module, 1) == NULL, "no declarations", "need no table");
    parsed_free(&p);
    printf("[%s] operator precedence\n", g_fail == fails_before ? "PASS" : "FAIL");
}

/* ---- Parts of the tree that later stages can choose to use ---- */

static const AstExpr *callee_base(const AstExpr *call) {
    return call && call->kind == EXPR_CALL && call->as.call.callee->kind == EXPR_MEMBER
               ? call->as.call.callee->as.member.base : NULL;
}

static bool is_name(const AstExpr *e, const char *name) {
    return e && e->kind == EXPR_IDENT && sv_eq_cstr(e->as.ident.name, name);
}

/* A result builder treats `else { }` as a branch without content, not as a missing one. */
static void run_else_tests(void) {
    static const struct { const char *src; bool has_body, has_else_if; uint32_t count; } cases[] = {
        {"if c { a() }", false, false, 0},
        {"if c { a() } else { }", true, false, 0},
        {"if c { a() } else { /* nothing */ }", true, false, 0},
        {"if c { a() } else { b(); d() }", true, false, 2},
        {"if c { a() } else if d { }", false, true, 0},
    };
    int fails_before = g_fail;
    for (size_t i = 0; i < COUNT(cases); i++) {
        Parsed p;
        parse_n(&p, cases[i].src, strlen(cases[i].src));
        const AstDecl *d = p.file && p.file->decl_count == 1 ? p.file->decls[0] : NULL;
        const AstStmt *s = d && d->kind == DECL_STMT ? d->as.stmt_decl.stmt : NULL;
        check(p.result.ok && s && s->kind == STMT_IF && (s->as.if_stmt.else_body != NULL) == cases[i].has_body &&
                  (s->as.if_stmt.else_if != NULL) == cases[i].has_else_if && s->as.if_stmt.else_count == cases[i].count,
              cases[i].src, "wrong else branch");
        parsed_free(&p);
    }
    printf("[%s] else branches\n", g_fail == fails_before ? "PASS" : "FAIL");
}

static void run_kept_parts_tests(void) {
    int fails_before = g_fail;
    Parsed p;

    PARSE_VALID(p, "for (a, b): (Int, [Double]) in xs where a > 1 { }");
    const AstStmt *s = first_stmt(&p);
    check(s && s->kind == STMT_FOR_IN && s->as.for_in.type && s->as.for_in.type->kind == TYPE_TUPLE &&
              s->as.for_in.type->as.tuple.elem_count == 2 && s->as.for_in.pattern->kind == PAT_TUPLE,
          "for x: T in", "keeps the type");
    parsed_free(&p);
    PARSE_VALID(p, "for case let x?: Int? in xs { }");
    s = first_stmt(&p);
    check(s && s->kind == STMT_FOR_IN && s->as.for_in.type && s->as.for_in.type->kind == TYPE_OPTIONAL,
          "for case x: T in", "keeps the type");
    parsed_free(&p);
    PARSE_VALID(p, "for x in xs { }");
    s = first_stmt(&p);
    check(s && s->kind == STMT_FOR_IN && !s->as.for_in.type, "for x in", "has no type");
    parsed_free(&p);

    static const char path[] = "\\A.b?.c[i + 1, k: f(\"]\")]!.0.1.g<Int>(x: 2).h(y:z:).self";
    static const struct { AstKeyPathCompKind kind; const char *name; uint32_t args, types; } want[] = {
        {KEYPATH_MEMBER, "b", 0, 0}, {KEYPATH_OPTIONAL_CHAIN, "", 0, 0}, {KEYPATH_MEMBER, "c", 0, 0},
        {KEYPATH_SUBSCRIPT, "", 2, 0}, {KEYPATH_FORCE_UNWRAP, "", 0, 0}, {KEYPATH_MEMBER, "0", 0, 0},
        {KEYPATH_MEMBER, "1", 0, 0}, {KEYPATH_MEMBER, "g", 0, 0}, {KEYPATH_SPECIALIZE, "", 0, 1},
        {KEYPATH_CALL, "", 1, 0}, {KEYPATH_MEMBER, "h", 0, 0}, {KEYPATH_CALL, "", 2, 0}, {KEYPATH_MEMBER, "self", 0, 0},
    };
    char src[128];
    snprintf(src, sizeof(src), "let k = %s", path);
    PARSE_VALID(p, src);
    const AstExpr *k = init_of(&p, 0);
    bool same = k && k->kind == EXPR_KEYPATH && k->as.keypath.comp_count == COUNT(want) &&
                k->as.keypath.path_raw.len == strlen(path) - 2;
    for (size_t i = 0; same && i < COUNT(want); i++) {
        const AstKeyPathComp *c = &k->as.keypath.comps[i];
        same = c->kind == want[i].kind && c->arg_count == want[i].args && c->type_arg_count == want[i].types &&
               sv_eq_cstr(c->name.name, want[i].name);
    }
    check(same, path, "is kept in pieces");
    if (same) {
        const AstKeyPathComp *index = &k->as.keypath.comps[3], *names = &k->as.keypath.comps[11];
        check(index->args[0].value->kind == EXPR_BINARY && sv_eq_cstr(index->args[1].label, "k") &&
                  index->args[1].value->kind == EXPR_CALL, path, "has expressions as index arguments");
        check(k->as.keypath.comps[5].loc.col == 36 && k->as.keypath.comps[6].loc.col == 38 &&
                  k->as.keypath.comps[6].name.loc.len == 1 && k->as.keypath.comps[1].loc.len == 1, path,
              "knows where its pieces are");
        check(!names->args[0].value && sv_eq_cstr(names->args[1].label, "z"), path, "has labels without values");
    }
    parsed_free(&p);

    PARSE_VALID(p, "let k = \\A.b [0].c");
    k = init_of(&p, 0);
    check(k && k->kind == EXPR_KEYPATH && k->as.keypath.comp_count == 3, "\\A.b [0].c", "is one key path");
    parsed_free(&p);

    PARSE_VALID(p, "@objc protocol P { var x: Int { @objc(isX) get @objc(setX:) set } }");
    const AstDecl *proto = p.file->decl_count ? p.file->decls[0] : NULL;
    const AstPatternBinding *b = proto && proto->kind == DECL_PROTOCOL && proto->as.type_decl.member_count == 1
                                     ? &proto->as.type_decl.members[0]->as.var_decl.bindings[0] : NULL;
    check(b && b->accessor_count == 2 && b->accessors[0].attrs.count == 1 && b->accessors[1].attrs.count == 1 &&
              sv_eq_cstr(b->accessors[0].attrs.items[0].name, "@objc") && b->accessors[1].attrs.items[0].has_args &&
              sv_eq_cstr(b->accessors[0].kind, "get") && sv_eq_cstr(b->accessors[1].kind, "set"),
          "@objc(name) on accessors", "is kept");
    if (b && b->accessor_count == 2) {
        StrView args = b->accessors[1].attrs.items[0].raw_args;
        check(args.len >= 5 && memcmp(args.ptr + (args.ptr[0] == '('), "setX:", 5) == 0, "@objc(setX:) set",
              "keeps the selector");
    }
    parsed_free(&p);

    /* A `#if` around cases stands next to the case before it. */
    PARSE_VALID(p, "switch x {\ncase 1:\n  a()\n#if A\ncase 2: b()\ncase 3, 4: c()\n#else\ndefault: d()\n#endif\n}");
    s = first_stmt(&p);
    const AstSwitchCase *cases = s && s->kind == STMT_SWITCH && s->as.switch_stmt.case_count == 2
                                     ? s->as.switch_stmt.cases : NULL;
    check(cases && cases[0].stmt_count == 1 && cases[0].stmts[0]->kind == STMT_EXPR && cases[1].if_config_count == 2 &&
              cases[1].if_config[0].case_count == 2 && cases[1].if_config[0].cases[1].pattern_count == 2 &&
              cases[1].if_config[1].case_count == 1 && cases[1].if_config[1].cases[0].is_default,
          "#if around cases", "keeps the cases of each branch");
    check(cases && cases[1].pattern_count == 1 && cases[1].patterns[0]->kind == PAT_ERROR && cases[1].stmt_count == 1 &&
              cases[1].if_config[0].stmt_count == 1 && cases[1].if_config[0].stmts[0]->kind == STMT_DECL &&
              cases[1].if_config[0].stmts[0]->as.decl->kind == DECL_MACRO,
          "#if around cases", "cannot be missed by stages that do not know about them");
    parsed_free(&p);
    PARSE_VALID(p, "switch x {\n#if A\n#if B\ncase 2: b()\n#endif\n#endif\ndefault: c()\n}");
    s = first_stmt(&p);
    cases = s && s->kind == STMT_SWITCH && s->as.switch_stmt.case_count == 2 ? s->as.switch_stmt.cases : NULL;
    check(cases && cases[0].if_config_count == 1 && cases[0].if_config[0].case_count == 1 &&
              cases[0].if_config[0].cases[0].if_config_count == 1 &&
              cases[0].if_config[0].cases[0].if_config[0].case_count == 1,
          "#if in #if around cases", "is nested in the tree too");
    parsed_free(&p);

    PARSE_VALID(p, "switch x {\n#warning(\"w\")\ncase 1: b()\n#if A\ncase 2: c()\n#elseif compiler(>=99)\n@what ( x\n#endif\n}");
    s = first_stmt(&p);
    cases = s && s->kind == STMT_SWITCH && s->as.switch_stmt.case_count == 3 ? s->as.switch_stmt.cases : NULL;
    check(cases && cases[0].directive && cases[0].directive->kind == EXPR_POUND_EXPR &&
              cases[0].patterns[0]->kind == PAT_ERROR && !cases[1].directive, "#warning between cases", "is kept");
    check(cases && cases[2].if_config_count == 2 && !cases[2].if_config[1].cases &&
              cases[2].if_config[1].case_count == 0 && cases[2].if_config[1].stmt_count == 1,
          "a branch the version excludes", "has a stand-in instead of cases");
    parsed_free(&p);

    /* Members chained in `#if`: each branch holds its own chain, on a placeholder for what comes before. */
    PARSE_VALID(p, "let v = v0.a()\n#if A\n.b()\n.c()\n#elseif B\n#else\n.d\n#if C\n.e()\n#endif\n#endif\n.f()");
    const AstExpr *cfg = callee_base(init_of(&p, 0)); /* `.f()` is applied to the result */
    if (cfg && (cfg->kind != EXPR_IF_CONFIG || cfg->as.if_config.clause_count != 3)) cfg = NULL;
    check(cfg && is_name(callee_base(cfg->as.if_config.base), "v0"), "members in #if", "keep what they are applied to");
    if (cfg) {
        const AstIfConfigClause *cl = cfg->as.if_config.clauses;
        check(cl[0].chain_base && callee_base(callee_base(cl[0].chain)) == cl[0].chain_base, "members in #if",
              "are kept in order");
        check(cl[1].chain && cl[1].chain == cl[1].chain_base, "empty #elseif", "adds nothing");
        const AstExpr *nested = cl[2].chain;
        check(nested->kind == EXPR_IF_CONFIG && nested->as.if_config.base->kind == EXPR_MEMBER &&
                  nested->as.if_config.base->as.member.base == cl[2].chain_base &&
                  callee_base(nested->as.if_config.clauses[0].chain) == nested->as.if_config.clauses[0].chain_base,
              "#if in #if around members", "is nested in the tree too");
        /* The documented way to select a branch */
        *cl[0].chain_base = *cfg->as.if_config.base;
        check(is_name(callee_base(callee_base(callee_base(cl[0].chain))), "v0"), "selecting a branch",
              "puts the chain on the base");
    }
    parsed_free(&p);
    PARSE_VALID(p, "let v = a\n#if A\n#if B\n.b()\n#endif\n.c()\n#elseif compiler(>=99)\n.d(\n#endif");
    cfg = init_of(&p, 0);
    check(p.file->decl_count == 1 && cfg && cfg->kind == EXPR_IF_CONFIG && is_name(cfg->as.if_config.base, "a") &&
              cfg->as.if_config.clause_count == 2 && !cfg->as.if_config.clauses[1].chain_base &&
              callee_base(cfg->as.if_config.clauses[0].chain) &&
              callee_base(cfg->as.if_config.clauses[0].chain)->kind == EXPR_IF_CONFIG,
          "#if directly in #if around members", "is part of the chain");
    parsed_free(&p);

    PARSE_VALID(p, "let c = { @MainActor @Sendable [weak a] (x: Int) in b() }");
    const AstExpr *closure = init_of(&p, 0);
    check(closure && closure->kind == EXPR_CLOSURE && closure->as.closure.attrs.count == 2 &&
              sv_eq_cstr(closure->as.closure.attrs.items[0].name, "@MainActor") &&
              closure->as.closure.capture_count == 1, "attributes of a closure", "are kept");
    parsed_free(&p);
    PARSE_VALID(p, "func f<@Marker T, U>() { }");
    const AstDecl *generic = p.file->decl_count ? p.file->decls[0] : NULL;
    check(generic && generic->kind == DECL_FUNC && generic->as.func_decl.generics.param_count == 2 &&
              generic->as.func_decl.generics.params[0].attrs.count == 1 &&
              generic->as.func_decl.generics.params[1].attrs.count == 0, "attributes of a generic parameter", "are kept");
    parsed_free(&p);

    /* All of these parts are counted. */
    static const struct { const char *with, *without; uint32_t more; } counted[] = {
        {"for x: [Int] in y { }", "for x in y { }", 2},
        {"let k = \\A.b[c, d: 1]", "let k = \\A.b", 2},
        {"let k = \\A.b<C>.d", "let k = \\A.b.d", 1},
        {"let v = a.b", "let v = a", 1},
    };
    for (size_t i = 0; i < COUNT(counted); i++) {
        PARSE_VALID(p, counted[i].without);
        const uint32_t nodes = p.result.node_count + counted[i].more;
        parsed_free(&p);
        PARSE_VALID(p, counted[i].with);
        check(p.result.node_count == nodes, counted[i].with, "counts its parts");
        parsed_free(&p);
    }
    uint32_t chain[2], switched[2];
    static const char *const chains[] = {"let v = a\n#if A\n.b\n#endif", "let v = a\n#if A\n.b.c\n#endif"};
    static const char *const switches[] = {"switch x {\n#if A\ncase 1: b()\n#endif\n}", "switch x {\n#if A\ncase 1: b(c)\n#endif\n}"};
    for (int i = 0; i < 2; i++) {
        PARSE_VALID(p, chains[i]);
        chain[i] = p.result.node_count;
        parsed_free(&p);
        PARSE_VALID(p, switches[i]);
        switched[i] = p.result.node_count;
        parsed_free(&p);
    }
    check(chain[1] == chain[0] + 1, "members in #if", "are counted");
    check(switched[1] == switched[0] + 1, "cases in #if", "are counted");
    printf("[%s] parts kept for later stages\n", g_fail == fails_before ? "PASS" : "FAIL");
}

/* Every source is a valid module interface and is rejected as ordinary source, there with `message` as the first
   error unless that is NULL. */
static const struct {
    const char *name, *src, *message;
} interface_cases[] = {
    {"members without bodies",
     "public struct S { public var a: Swift::Int { get }\n"
     "public subscript(i: Swift::Int) -> Swift::Int { get } }\n"
     "public class C { deinit }", NULL},
    {"default argument of a required method",
     "public protocol P { func copy(with zone: Swift.Int? = nil) -> Any }",
     "default argument not permitted in a protocol requirement"},
    {"default argument after one without",
     "public protocol P { func image(size: Swift.Int, attributes: [Swift.String : Any] = [:]) -> Swift.Int? }",
     "default argument not permitted in a protocol requirement"},
    {"default argument of a required initializer",
     "public protocol P { init(value: Swift.Int = 0) }",
     "default argument not permitted in a protocol requirement"},
    {"constant with a getter", "public let environ: Swift.Int { get }", NULL},
    {"static constant with a getter", "public struct S { public static let zero: Swift.Int { get } }", NULL},
    {"constant with a getter that has a body", "public let limit: Swift.Int { get { 1 } }",
     "'let' declarations cannot have accessors"},
};

/* Declarations without bodies are only valid in a module interface, which its first line identifies. */
static void run_interface_tests(void) {
    int fails_before = g_fail;
    char src[512];
    Parsed p;
    for (size_t i = 0; i < COUNT(interface_cases); i++) {
        const char *name = interface_cases[i].name, *body = interface_cases[i].src;
        const char *message = interface_cases[i].message;
        int n = snprintf(src, sizeof(src), "// swift-interface-format-version: 1.0\n%s", body);
        if (n < 0 || (size_t)n >= sizeof(src)) abort();
        parse_n(&p, src, (size_t)n);
        check(p.result.ok, name, p.result.first_error.msg ? p.result.first_error.msg : "not ok");
        parsed_free(&p);
        parse_n(&p, body, strlen(body));
        check(!p.result.ok, name, "accepted in ordinary source");
        if (message) {
            check(p.result.first_error.msg && strcmp(p.result.first_error.msg, message) == 0, name,
                  p.result.first_error.msg ? p.result.first_error.msg : "no message");
        }
        parsed_free(&p);
    }

    /* The tree keeps what was accepted. */
    static const char kept[] = "// swift-interface-format-version: 1.0\n"
                               "public let environ: Swift.Int { get }\n"
                               "public protocol P { func copy(with zone: Swift.Int? = nil) -> Any }";
    parse_n(&p, kept, strlen(kept));
    const AstPatternBinding *b = binding(&p, 0);
    check(b && p.file->decls[0]->kind == DECL_LET && b->type && b->accessor_count == 1 &&
          sv_eq_cstr(b->accessors[0].kind, "get") && !b->accessors[0].has_body, "constant with a getter", "wrong tree");
    const AstDecl *proto = p.file->decl_count == 2 ? p.file->decls[1] : NULL;
    const AstDecl *func = proto && proto->kind == DECL_PROTOCOL && proto->as.type_decl.member_count == 1
                              ? proto->as.type_decl.members[0] : NULL;
    check(func && func->kind == DECL_FUNC && func->as.func_decl.param_count == 1 &&
          func->as.func_decl.params[0].default_val, "default argument of a required method", "wrong tree");
    parsed_free(&p);
    printf("[%s] module interfaces\n", g_fail == fails_before ? "PASS" : "FAIL");
}

/* Nesting deeper than the parser supports must end in an error, not a crash. */
static void *run_nesting_tests(void *unused) {
    (void)unused;
    static const char *const openers[] = {"(", "[", "{", "f {", "a ? ", "-(", "[[", "((a, ",
                                          "if x {", "if ", "switch ", "\"\\(", "let a: (", "await "};
    enum { DEPTH = 20000 };
    int fails_before = g_fail;
    for (size_t i = 0; i < COUNT(openers); i++) {
        size_t n = strlen(openers[i]);
        char *src = malloc(n * DEPTH);
        if (!src) abort();
        for (size_t k = 0; k < DEPTH; k++) memcpy(src + k * n, openers[i], n);
        Parsed p;
        parse_n(&p, src, n * DEPTH);
        check(!p.result.ok, openers[i], "accepted unbounded nesting");
        parsed_free(&p);
        free(src);
    }
    printf("[%s] deep nesting\n", g_fail == fails_before ? "PASS" : "FAIL");
    return NULL;
}

/* Sanitizers make stack frames many times larger, so this part gets a stack to match. */
static void run_nesting_tests_on_big_stack(void) {
    pthread_attr_t attr;
    pthread_t thread;
    if (pthread_attr_init(&attr) != 0 || pthread_attr_setstacksize(&attr, (size_t)128 << 20) != 0 ||
        pthread_create(&thread, &attr, run_nesting_tests, NULL) != 0 || pthread_join(thread, NULL) != 0) {
        check(false, "deep nesting", "cannot run on its own thread");
    }
    pthread_attr_destroy(&attr);
}

static void show_unsafe_dot(Text *t, const AstExpr *e) {
    if (!e) { put(t, sv_from_cstr("<null>")); return; }
    switch (e->kind) {
        case EXPR_IDENT: put(t, e->as.ident.name); return;
        case EXPR_INT: put(t, e->as.lit); return;
        case EXPR_IMPLICIT_MEMBER:
            put(t, sv_from_cstr("."));
            put(t, e->as.ident.name);
            return;
        case EXPR_MEMBER:
            show_unsafe_dot(t, e->as.member.base);
            put(t, sv_from_cstr("."));
            put(t, e->as.member.member.name);
            return;
        case EXPR_CALL:
            show_unsafe_dot(t, e->as.call.callee);
            put(t, sv_from_cstr("("));
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
                if (i) put(t, sv_from_cstr(", "));
                show_unsafe_dot(t, e->as.call.args[i].value);
            }
            put(t, sv_from_cstr(")"));
            return;
        case EXPR_UNSAFE:
            put(t, sv_from_cstr("unsafe("));
            show_unsafe_dot(t, e->as.unary.inner);
            put(t, sv_from_cstr(")"));
            return;
        case EXPR_TERNARY:
            put(t, sv_from_cstr("("));
            show_unsafe_dot(t, e->as.ternary.cond);
            put(t, sv_from_cstr(" ? "));
            show_unsafe_dot(t, e->as.ternary.then_expr);
            put(t, sv_from_cstr(" : "));
            show_unsafe_dot(t, e->as.ternary.else_expr);
            put(t, sv_from_cstr(")"));
            return;
        default:
            put(t, sv_from_cstr("<?>"));
            return;
    }
}

static void run_unsafe_dot_tests(void) {
    static const struct { const char *src, *expected; } cases[] = {
        {"let s: S = unsafe .init(1)", "unsafe(.init(1))"},
        {"let s: S = unsafe .bar", "unsafe(.bar)"},
        {"let s: S = unsafe/*.c*/.bar", "unsafe(.bar)"},
        {"let s: S = unsafe\xC2\xA0" ".bar", "unsafe(.bar)"},
        {"let s: S = unsafe .`default`", "unsafe(.default)"},
        {"let s: S = unsafe .a.b", "unsafe(.a.b)"},
        {"let s = unsafe.bar", "unsafe.bar"},
        {"let s = unsafe . bar", "unsafe.bar"},
        {"let s = unsafe ./*c*/bar", "unsafe.bar"},
        {"let s = unsafe .\nbar", "unsafe.bar"},
        {"let s = unsafe\n.bar", "unsafe.bar"},
        {"let s = unsafe\xC2\xA0" ".\xC2\xA0" "bar", "unsafe.bar"},
        {"let s = unsafe . 0", "unsafe.0"},
        {"let s = unsafe.bar()", "unsafe.bar()"},
        {"let s: S = c ? unsafe .a : unsafe .b", "(c ? unsafe(.a) : unsafe(.b))"},
        {"f(unsafe .bar)", "f(unsafe(.bar))"},
    };
    int fails_before = g_fail;
    for (size_t i = 0; i < COUNT(cases); i++) {
        Parsed p;
        PARSE_VALID(p, cases[i].src);
        const AstExpr *e = init_of(&p, 0);
        if (!e && p.file->decl_count == 1 && p.file->decls[0]->kind == DECL_STMT &&
            p.file->decls[0]->as.stmt_decl.stmt->kind == STMT_EXPR) {
            e = p.file->decls[0]->as.stmt_decl.stmt->as.expr;
        }
        Text t = {0};
        show_unsafe_dot(&t, e);
        if (strcmp(t.buf, cases[i].expected) != 0)
            printf("  unsafe_dot got      %s\n  unsafe_dot expected %s\n", t.buf, cases[i].expected);
        check(p.result.ok && strcmp(t.buf, cases[i].expected) == 0, cases[i].src, "wrong unsafe dot parse tree");
        parsed_free(&p);
    }
    Parsed p;
    parse_n(&p, "f(unsafe .)", strlen("f(unsafe .)"));
    const AstDecl *d = p.file && p.file->decl_count == 1 ? p.file->decls[0] : NULL;
    const AstExpr *call = d && d->kind == DECL_STMT && d->as.stmt_decl.stmt->kind == STMT_EXPR
                              ? d->as.stmt_decl.stmt->as.expr
                              : NULL;
    const AstExpr *arg = call && call->kind == EXPR_CALL && call->as.call.arg_count == 1
                             ? call->as.call.args[0].value
                             : NULL;
    check(!p.result.ok && arg && arg->kind != EXPR_UNSAFE, "f(unsafe .)", "must not treat trailing dot as unsafe modifier");
    parsed_free(&p);
    printf("[%s] unsafe dot\n", g_fail == fails_before ? "PASS" : "FAIL");
}

int main(void) {
    run_table(valid_cases, COUNT(valid_cases), true);
    run_table(invalid_cases, COUNT(invalid_cases), false);
    run_tree_tests();
    run_unsafe_dot_tests();
    run_operator_tests();
    run_kept_parts_tests();
    run_else_tests();
    run_interface_tests();
    run_nesting_tests_on_big_stack();
    run_truncated(valid_cases, COUNT(valid_cases));
    run_truncated(invalid_cases, COUNT(invalid_cases));
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
