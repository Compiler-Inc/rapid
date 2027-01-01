// Protocol extension members returning opaque types, called on existentials (opened existential substitution).

protocol BaseP {
    func tag() -> Int
}

protocol P: BaseP {
    func label() -> String
}

protocol P2 {
    func second() -> String
}

protocol R {
    func rval() -> String
}

protocol Q: R {
    func describe() -> String
}

protocol ClassQ: AnyObject {
    func cname() -> String
}

protocol Key {
    associatedtype Value
    static var seed: Value { get }
}

struct IntKey: Key {
    static var seed: Int { 7 }
}

struct WrapErr: Error {}

final class RefBox {
    let id: Int
    nonisolated(unsafe) static var alive = 0
    init(_ id: Int) { self.id = id; RefBox.alive += 1 }
    deinit { RefBox.alive -= 1 }
}

private struct SmallWrap<T: BaseP>: Q {
    let base: T
    func describe() -> String { "small:\(base.tag())" }
    func rval() -> String { "r:\(base.tag())" }
}

private struct BigWrap<T: P, K: Key>: Q {
    let base: T
    let a: Int
    let b: Int
    let c: Int
    let d: Int
    let box: RefBox
    let extra: String
    let fn: (K.Value) -> Int
    func describe() -> String {
        "big:\(base.label()):\(base.tag()):\(a + b + c + d):\(box.id):\(extra):\(fn(K.seed))"
    }
    func rval() -> String { "bigR:\(box.id)" }
}

private struct WrapP2<T: P2>: Q {
    let base: T
    let extra: Int
    func describe() -> String { "p2:\(base.second()):\(extra)" }
    func rval() -> String { "p2R:\(extra)" }
}

private struct ChainWrap<T: BaseP>: BaseP {
    let base: T
    func tag() -> Int { base.tag() * 2 + 1 }
}

private final class ObjWrap<T: BaseP>: ClassQ {
    let base: T
    init(_ base: T) { self.base = base }
    func cname() -> String { "obj:\(base.tag())" }
}

private struct StaticWrap<T: BaseP>: Q {
    let kind: T.Type
    let n: Int
    func describe() -> String { "static:\(n)" }
    func rval() -> String { "staticR:\(n)" }
}

extension BaseP {
    func smallWrapped() -> some Q { SmallWrap(base: self) }
    func objWrapped() -> some ClassQ { ObjWrap(self) }
    func optObjWrapped(_ flag: Bool) -> (some ClassQ)? { flag ? ObjWrap(self) : nil }
    func next() -> some BaseP { ChainWrap(base: self) }
    static func staticWrapped(_ n: Int) -> some Q { StaticWrap<Self>(kind: Self.self, n: n) }
    func throwingWrapped(_ fail: Bool) throws -> some Q {
        if fail { throw WrapErr() }
        return StaticWrap<Self>(kind: Self.self, n: tag())
    }
}

extension P {
    func bigWrapped<K: Key>(_ k: K.Type, extra: String, perform: @escaping (K.Value) -> Int) -> some Q {
        BigWrap<Self, K>(base: self, a: 1, b: 2, c: 3, d: 4, box: RefBox(tag()), extra: extra, fn: perform)
    }
    func optWrapped(_ flag: Bool) -> (some Q)? { flag ? SmallWrap(base: self) : nil }
    func pairWrapped() -> (some Q, Int) { (SmallWrap(base: self), tag() + 1) }
    func arrWrapped() -> [some Q] { [SmallWrap(base: self)] }
}

extension P2 {
    var wrappedProp: some Q { WrapP2(base: self, extra: 42) }
    subscript(_ k: Int) -> some Q { WrapP2(base: self, extra: k) }
}

struct SmallItem: P, P2 {
    let n: Int
    func tag() -> Int { n }
    func label() -> String { "S\(n)" }
    func second() -> String { "P2S\(n)" }
}

struct BigItem: P, P2 {
    let a: Int
    let b: Int
    let c: Int
    let d: Int
    let s: String
    func tag() -> Int { a + b + c + d }
    func label() -> String { s }
    func second() -> String { "P2B\(s)" }
}

func acceptQ<V: Q>(_ v: V) -> String { "\(v.describe())|\(v.rval())" }
func acceptR<V: R>(_ v: V) -> String { v.rval() }

func eraseSmall(_ p: any BaseP) -> any Q { p.smallWrapped() }
func eraseInherited(_ p: any P) -> any Q { p.smallWrapped() }
func eraseToBaseProto(_ p: any P) -> any R { p.smallWrapped() }
func eraseBig(_ p: any P, extra: String) -> any Q {
    p.bigWrapped(IntKey.self, extra: extra) { $0 * 3 }
}
func eraseClass(_ p: any BaseP) -> any ClassQ { p.objWrapped() }
func eraseOptClass(_ p: any BaseP, _ flag: Bool) -> (any ClassQ)? { p.optObjWrapped(flag) }
func eraseOpt(_ p: any P, _ flag: Bool) -> (any Q)? { p.optWrapped(flag) }
func erasePair(_ p: any P) -> (any Q, Int) { p.pairWrapped() }
func eraseArr(_ p: any P) -> [any Q] { p.arrWrapped() }
func eraseProp(_ p: any BaseP & P2) -> any Q { p.wrappedProp }
func eraseSub(_ p: any BaseP & P2, _ k: Int) -> any Q { p[k] }
func eraseChain(_ p: any BaseP) -> any BaseP { p.next().next() }
func eraseStatic(_ m: any BaseP.Type, _ n: Int) -> any Q { m.staticWrapped(n) }
func eraseThrowing(_ p: any BaseP, _ fail: Bool) throws -> any Q { try p.throwingWrapped(fail) }
func eraseAndForward(_ p: any P) -> String {
    let q: any Q = p.bigWrapped(IntKey.self, extra: "dir") { $0 + 100 }
    return acceptQ(q) + "/" + acceptR(q)
}
