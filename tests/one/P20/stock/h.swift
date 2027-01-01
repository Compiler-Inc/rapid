// The functions of ../prelude.swift for the stock compiler. They write what test_paths.c writes.
import Darwin

@_silgen_name("p20_choose") func choose(_ ways: UInt32) -> UInt32
@_silgen_name("p20_end") func end() -> Never
@_silgen_name("p20_run") func run(_ name: UnsafePointer<CChar>, _ path: @convention(c) () -> Void)

nonisolated(unsafe) var objects = 0, numbers = 0, quiet = false
func say(_ s: String) { if !quiet { print(s, terminator: "") } }

public class Obj { let id: Int; init() { objects += 1; id = objects }; deinit { say("-\(id) ") } }
public class Sub: Obj {}
public final class Err: Obj, Error, @unchecked Sendable {}
public enum Shape { case empty; case one(Obj); case two(Obj, Obj); case num(Int) }
public enum Plain { case red; case green; case blue }
public indirect enum Tree { case leaf; case node(Tree, Obj, Tree) }
public enum Either<L, R> { case left(L); case right(R) }
public enum Bad: Error { case small; case large(Obj) }
extension Obj: @unchecked Sendable {}
public enum Growing { case first; case second(Obj) }
public struct Items {
    var place = Obj()
    public mutating func next() -> Obj? { make("next(\(place.id))") { choose(2) == 0 ? nil : Obj() } }
}

func text<T>(_ x: T) -> String {
    if T.self == Obj?.self { let o = x as! Obj?; return o.map { "some.\($0.id)" } ?? "none" }
    if let s = x as? Shape?, T.self == Shape?.self { return s.map { "some." + text($0) } ?? "none" }
    if let m = x as? (Shape?, Plain) { return text(m.0) + "," + text(m.1) }
    if let e = x as? Either<Obj?, (Shape, Obj)> {
        switch e { case .left(let o): return "left." + text(o); case .right(let p): return "right.(" + text(p.0) + "," + text(p.1) + ")" }
    }
    switch x as Any {
    case let o as Obj: return "\(o.id)"
    case let n as Int: return "#\(n)"
    case let b as Bool: return b ? "#1" : "#0"
    case let e as any Error where e is Bad:
        if case .large(let o) = e as! Bad { return "large.\(o.id)" }
        return "small"
    case let s as Shape:
        switch s {
        case .empty: return "empty"
        case .one(let o): return "one.\(o.id)"
        case .two(let o, let p): return "two.(\(o.id),\(p.id))"
        case .num(let n): return "num.#\(n)"
        }
    case let t as Tree:
        if case .node(let l, let o, let r) = t { return "node.(\(text(l)),\(o.id),\(text(r)))" }
        return "leaf"
    case let g as Growing:
        if case .second(let o) = g { return "second.\(o.id)" }
        return "first"
    case let e as Either<Obj, Obj>:
        switch e { case .left(let o): return "left.\(o.id)"; case .right(let o): return "right.\(o.id)" }
    case let p as (Shape, Shape): return text(p.0) + "," + text(p.1)
    case let p as (Either<Obj, Obj>, Either<Obj, Obj>): return text(p.0) + "," + text(p.1)
    default: return "\(x)"
    }
}
func make<T>(_ name: String, _ value: () -> T) -> T {
    let v = value()
    say(name + "=" + text(v) + " ")
    return v
}
func newShape() -> Shape {
    switch choose(4) {
    case 0: return .empty
    case 1: return .one(Obj())
    case 2: let o = Obj(); return .two(o, Obj())
    default: numbers += 1; return .num(numbers)
    }
}
func newTree(_ depth: Int) -> Tree {
    if depth > 2 || choose(2) == 0 { return .leaf }
    let l = newTree(depth + 1), o = Obj()
    return .node(l, o, newTree(depth + 1))
}
func newEither<T>() -> Either<T, Obj> { choose(2) == 0 ? .left(Obj() as! T) : .right(Obj()) }

public func yes() -> Bool { make("yes") { choose(2) == 1 } }
public func no() -> Bool { make("no") { choose(2) == 1 } }
public func a() { say("a ") }
public func b() { say("b ") }
public func c() { say("c ") }
public func d() { say("d ") }
public func use(_ o: Obj) { say("use(\(o.id)) ") }
public func useInt(_ n: Int) { say("useInt(#\(n)) ") }
public func check(_ o: Obj) -> Bool { make("check(\(o.id))") { choose(2) == 1 } }
public func same(_ a: Obj, _ b: Obj) -> Bool { make("same(\(a.id),\(b.id))") { choose(2) == 1 } }
public func make() -> Obj { make("make") { Obj() } }
public func makeInt() -> Int { make("makeInt") { numbers += 1; return numbers } }
public func makeShape() -> Shape { make("makeShape", newShape) }
public func makePlain() -> Plain { make("makePlain") { [Plain.red, .green, .blue][Int(choose(3))] } }
public func makeTree() -> Tree { make("makeTree") { newTree(0) } }
public func makeGrowing() -> Growing { make("makeGrowing") { choose(2) == 0 ? .first : .second(Obj()) } }
public func makeMaybe() -> Obj? { make("makeMaybe") { choose(2) == 0 ? nil : Obj() } }
public func makeOne() -> Obj { make("makeOne") { choose(2) == 0 ? Obj() : Sub() } }
public func makeAny() -> Any { make("makeAny") { () -> Any in let n = choose(3); if n == 0 { return Obj() }; if n == 1 { return newShape() }; numbers += 1; return numbers } }
public func makePair() -> (Shape, Shape) { make("makePair") { let s = newShape(); return (s, newShape()) } }
public func makeMaybeShape() -> Shape? { make("makeMaybeShape") { choose(2) == 0 ? nil : newShape() } }
public func makeMixed() -> (Shape?, Plain) {
    make("makeMixed") { let s: Shape? = choose(2) == 0 ? nil : newShape(); return (s, [Plain.red, .green, .blue][Int(choose(3))]) }
}
public func makeNest() -> Either<Obj?, (Shape, Obj)> {
    make("makeNest") { if choose(2) == 0 { return .left(choose(2) == 0 ? nil : Obj()) }; let s = newShape(); return .right((s, Obj())) }
}
public func makeItems() -> Items { let i = Items(); say("makeItems=\(i.place.id) "); return i }
public func makeBad() -> Bad { make("makeBad") { choose(2) == 0 ? .small : .large(Obj()) } }
public func makeEither<T>(_ like: T) -> Either<T, Obj> { make("makeEither(\(text(like)))") { newEither() } }
public func pairOf<T>(_ like: T) -> (Either<T, Obj>, Either<T, Obj>) {
    make("pairOf(\(text(like)))") { let e: Either<T, Obj> = newEither(); return (e, newEither()) }
}
public func useAny<T>(_ value: T) { say("useAny(\(text(value))) ") }
func thrown(_ name: String) -> Err { let e = Err(); say("\(name)!\(e.id) "); return e }
public func mayFail() throws -> Obj { if choose(2) == 1 { throw thrown("mayFail") }; return make("mayFail") { Obj() } }
public func mayFailMaybe() throws -> Obj? {
    if choose(2) == 1 { throw thrown("mayFailMaybe") }
    return make("mayFailMaybe") { choose(2) == 0 ? nil : Obj() }
}
public func mayFailBad() throws(Bad) -> Obj {
    if choose(2) == 0 { return make("mayFailBad") { Obj() } }
    let bad: Bad = choose(2) == 0 ? .small : .large(Obj())
    say("mayFailBad!\(text(bad)) ")
    throw bad
}
public func fail() throws { if choose(2) == 1 { throw thrown("fail") }; say("fail ") }
public func failBad() throws {
    if choose(2) == 0 { say("failBad "); return }
    if choose(2) == 0 { throw thrown("failBad") }
    let bad: Bad = choose(2) == 0 ? .small : .large(Obj())
    say("failBad!\(text(bad)) ")
    throw bad
}
public func stop() -> Never { say("stop= end"); end() }

func leave() { say("return"); quiet = true; print() }
func leave<T>(_ value: T) { say("return " + text(value)); quiet = true; print() }
func attempt<T>(_ body: () throws -> T) {
    do { let v = try body(); if T.self == Void.self { leave() } else { leave(v) } } catch { say("throw " + text(error)); quiet = true; print() }
}

public indirect enum Chain<T> { case end; case link(T, Chain<T>) }
func text<T>(_ c: Chain<T>) -> String { if case .link(let x, let rest) = c { return "link.(\(text(x)),\(text(rest)))" }; return "end" }
func newChain<T>(_ depth: Int) -> Chain<T> {
    if depth > 2 || choose(2) == 0 { return .end }
    let x = Obj() as! T
    return .link(x, newChain(depth + 1))
}
public func makeChain<T>(_ like: T) -> Chain<T> { let c: Chain<T> = newChain(0); say("makeChain(\(text(like)))=\(text(c)) "); return c }
public func makeDone() -> Either<(), Bad> {
    if choose(2) == 0 { say("makeDone=left. "); return .left(()) }
    let bad: Bad = choose(2) == 0 ? .small : .large(Obj())
    say("makeDone=right.\(text(bad)) ")
    return .right(bad)
}
public func makeMaybeMaybe() -> Obj?? {
    let m: Obj?? = choose(2) == 0 ? .none : .some(choose(2) == 0 ? nil : Obj())
    say("makeMaybeMaybe=" + (m.map { "some." + text($0) } ?? "none") + " ")
    return m
}
public func checkFails(_ o: Obj) throws -> Bool {
    if choose(2) == 1 { throw thrown("checkFails(\(o.id))") }
    return make("checkFails(\(o.id))") { choose(2) == 1 }
}
public func yesFails() throws -> Bool { if choose(2) == 1 { throw thrown("yesFails") }; return make("yesFails") { choose(2) == 1 } }
