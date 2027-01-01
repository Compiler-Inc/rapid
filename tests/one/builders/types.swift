// Result builders of every kind, and types and protocols that use them. Compiled by the stock compiler.
//
// When a member without a builder of its own takes the builder of a protocol's requirement. Found by experiment with
// Swift 6.4.4, the same in language modes 6 and 5; the functions take... and keep... of uses.swift show each point:
// 1. The member must stand in the very declaration (the type, or one extension) that holds the conformance. The type
//    states it and the member is in an extension, or the other way round, or two different extensions: no builder.
// 2. A conformance that is only implied counts too, over any number of steps (`S: Q` where `Q: P`), and belongs to the
//    declaration that states Q. If several could hold it: the one that states P by name, else the type itself, else the
//    first extension, in the order of the files on the command line and then of the lines.
// 3. The member must be the witness: an overload or another label takes nothing. The default in an extension of a
//    protocol takes nothing. An override takes nothing from its superclass: neither the builder of the
//    member there nor that of a conformance there. A parameter takes no builder from the parameter of the requirement.
// 4. A requirement without a builder does not count. Several with the same builder are fine. Two different builders are
//    an error ("ambiguous result builder inferred for 'a'"), also if one protocol refines the other. But only those of
//    the member's own declaration count: `S: P { a }` and `extension S: PB { }` gives P's builder and no error.
// 5. A builder that the member has itself wins, without an error. A `return` in the member's own body (also inside an
//    `if`, but not inside a closure) means no builder, and then two different ones are no error either.
import Foundation

nonisolated(unsafe) var said: [String] = []
@discardableResult func say<T>(_ t: T) -> T { said.append("\(t)"); return t }
struct Oops: Error, Equatable { var n = 0 }
func risky(_ n: Int) throws -> Int { if n > 2 { throw Oops(n: n) }; return n * 10 }

/* ---- Builders ---- */

@resultBuilder enum Lines {
    static func buildExpression(_ x: Int) -> [String] { say("int"); return ["\(x)"] }
    static func buildExpression(_ x: String) -> [String] { say("text"); return [x] }
    static func buildExpression(_ x: [String]) -> [String] { say("list"); return x }
    static func buildExpression(_ x: Void) -> [String] { say("void"); return [] }
    static func buildBlock(_ x: [String]...) -> [String] { say("block \(x.count)"); return x.flatMap { $0 } }
    static func buildOptional(_ x: [String]?) -> [String] { say("optional"); return x ?? ["none"] }
    static func buildEither(first x: [String]) -> [String] { say("first"); return ["<"] + x }
    static func buildEither(second x: [String]) -> [String] { say("second"); return [">"] + x }
    static func buildArray(_ x: [[String]]) -> [String] { say("array \(x.count)"); return x.flatMap { $0 + [";"] } }
    static func buildLimitedAvailability(_ x: [String]) -> [String] { say("limited"); return x + ["new"] }
    static func buildFinalResult(_ x: [String]) -> [String] { say("final"); return x + ["end"] }
}
@resultBuilder struct Fixed {
    static func buildBlock() -> String { "()" }
    static func buildBlock(_ a: Int) -> String { "(\(a))" }
    static func buildBlock(_ a: Int, _ b: String) -> String { "(\(a) \(b))" }
    static func buildBlock(_ a: String, _ b: Int) -> String { "[\(a) \(b)]" }
    static func buildBlock<T>(_ a: Int, _ b: T, _ c: Double) -> String { "(\(a) \(b) \(c))" }
}
@resultBuilder enum Sum { static func buildBlock(_ x: Int...) -> Int { 100 + x.reduce(0, +) } }
@resultBuilder enum Product { static func buildBlock(_ x: Int...) -> Int { 1000 + x.reduce(1, *) } }
@resultBuilder enum Older {
    static func buildBlock(_ x: Int...) -> Int { x.reduce(0, +) }
    static func buildIf(_ x: Int?) -> Int { x ?? -1 }
}
enum Either<A, B> { case a(A), b(B) }
struct Many<each V> { var v: (repeat each V) }
@resultBuilder enum Tree {
    static func buildBlock() -> Many< > { Many(v: ()) }
    static func buildBlock<A>(_ a: A) -> A { a }
    static func buildBlock<A, B, each C>(_ a: A, _ b: B, _ c: repeat each C) -> Many<A, B, repeat each C> { Many(v: (a, b, repeat each c)) }
    static func buildOptional<A>(_ x: A?) -> A? { x }
    static func buildEither<A, B>(first x: A) -> Either<A, B> { .a(x) }
    static func buildEither<A, B>(second x: B) -> Either<A, B> { .b(x) }
    static func buildArray<A>(_ x: [A]) -> [A] { x }
}
@resultBuilder enum Steps {
    static func buildPartialBlock<A>(first x: A) -> A { x }
    static func buildPartialBlock<A, B>(accumulated x: A, next y: B) -> Many<A, B> { Many(v: (x, y)) }
    static func buildOptional<A>(_ x: A?) -> A? { x }
    static func buildEither<A, B>(first x: A) -> Either<A, B> { .a(x) }
    static func buildEither<A, B>(second x: B) -> Either<A, B> { .b(x) }
}
@resultBuilder enum Joined {
    static func buildExpression(_ x: String) -> String { x }
    static func buildExpression(_ x: some BinaryInteger) -> String { "#\(x)" }
    static func buildPartialBlock(first x: String) -> String { x }
    static func buildPartialBlock(accumulated x: String, next y: String) -> String { "\(x)-\(y)" }
    static func buildArray(_ x: [String]) -> String { x.joined(separator: "+") }
    static func buildFinalResult(_ x: String) -> String { "{\(x)}" }
    static func buildFinalResult(_ x: String) -> Int { x.count }
}
@resultBuilder enum Small {
    static func buildExpression(_ x: Int8) -> String { "Int8 \(x)" }
    static func buildExpression(_ x: Character) -> String { "Character \(x)" }
    static func buildBlock(_ x: String...) -> [String] { x }
}
@resultBuilder enum Numbers {
    static func buildExpression(_ x: Int) -> String { "Int \(x)" }
    static func buildExpression(_ x: Double) -> String { "Double \(x)" }
    static func buildExpression(_ x: Character) -> String { "Character \(x)" }
    static func buildExpression(_ x: Bool?) -> String { "Bool? \(String(describing: x))" }
    static func buildExpression(_ x: [Int16]) -> String { "Int16s \(x)" }
    static func buildExpression(_ x: [String: Float]) -> String { "Floats \(x)" }
    static func buildBlock(_ x: String...) -> [String] { x }
}
struct Hidden { var text: String; init<T>(_ t: T) { text = "\(T.self)=\(t)" } }
@resultBuilder enum Hide {
    static func buildBlock<A>(_ a: A) -> A { a }
    static func buildBlock<A, B>(_ a: A, _ b: B) -> (A, B) { (a, b) }
    static func buildOptional<A>(_ x: A?) -> A? { x }
    static func buildEither<A, B>(first x: A) -> Either<A, B> { .a(x) }
    static func buildEither<A, B>(second x: B) -> Either<A, B> { .b(x) }
    static func buildLimitedAvailability<A>(_ x: A) -> Hidden { Hidden(x) }
}
@resultBuilder enum Collect<T> {
    static func buildExpression(_ x: T) -> [T] { [x] }
    static func buildExpression(_ x: [T]) -> [T] { x }
    static func buildBlock(_ x: [T]...) -> [T] { x.flatMap { $0 } }
    static func buildOptional(_ x: [T]?) -> [T] { x ?? [] }
    static func buildEither(first x: [T]) -> [T] { x }
    static func buildEither(second x: [T]) -> [T] { x.reversed() }
    static func buildArray(_ x: [[T]]) -> [T] { x.flatMap { $0 } }
}

/* The type of a view, and of a value inside it: which branch was taken shows in the text of the value. */
func kind<T>(_ t: T) -> String { String(describing: type(of: t)) }

/* ---- Functions with a builder parameter ---- */

func lines(@Lines _ body: () throws -> [String]) rethrows -> [String] { try body() }
func linesOf(_ n: Int, @Lines _ body: (Int, String) -> [String]) -> [String] { body(n, "n\(n)") + body(n + 1, "next") }
func later(@Lines _ body: @escaping () -> [String]) -> () -> [String] { body }
func tree<T>(@Tree _ body: () -> T) -> T { body() }
func treeOf<U, T>(_ u: U, @Tree _ body: (U) -> T) -> T { body(u) }
func collect<T>(_ t: T.Type = T.self, @Collect<T> _ body: () -> [T]) -> [T] { body() }
func two(@Sum first: () -> Int, @Product second: () -> Int) -> (Int, Int) { (first(), second()) }
func pick(@Collect<Double> _ body: () -> [Double]) -> String { "doubles \(body())" }
func pick(@Lines _ body: () -> [String]) -> String { "lines \(body())" }
func waits(@Lines _ body: () async throws -> [String]) async rethrows -> [String] { try await body() }
struct Holder {
    var n: Int
    var make: () -> [String]
    init(_ n: Int, @Lines make: @escaping () -> [String]) { self.n = n; self.make = make }
    func with(@Lines _ more: (Holder) -> [String]) -> [String] { make() + more(self) }
}
struct Fields { @Lines var body: () -> [String]; @Sum var sum: Int }
enum Shape { case dot, line(Int), box(w: Int, h: Int), name(String), group([Shape]) }
struct Bag<T> { var items: [T] }
class Animal { var n = 1; @Sum func legs() -> Int { n; 3 } }

/* ---- Protocols whose requirements have builders ---- */

protocol Summed { @Sum var a: Int { get } }
protocol Refines: Summed { }
protocol RefinesMore: Refines { }
protocol Multiplied { @Product var a: Int { get } }
protocol SummedToo { @Sum var a: Int { get } }
protocol Runs { func run(@Sum _ body: () -> Int) -> Int }
protocol WithDefault { @Sum var a: Int { get } }
protocol NoBuilder { var a: Int { get } }
protocol Requires { @Lines func f(_ n: Int) -> [String]; @Lines static func make() -> [String]; @Lines subscript(i: Int) -> [String] { get } }
protocol Part { associatedtype Body; @Tree var body: Body { get } }
struct StatedByType: Summed { }
struct MemberInType { var a: Int { 1 } }
struct Bare { }
struct Bare2 { }
struct Bare4 { }
struct Bare3: Summed { }
class NoConformance { var a: Int { 1 } }
