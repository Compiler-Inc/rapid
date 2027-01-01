import Foundation

struct ImplA: SubA {
    typealias X = Int
    func getX() -> Int { 42 }
    func tag() -> String { "subA" }
}

struct ImplB: SubB {
    typealias B = Int
    typealias A = String
    func pair() -> (Int, String) { (7, "seven") }
    func label() -> String { "subB" }
}

struct ImplY: SubY {
    typealias X = Int
    typealias Y = String
    func getX() -> Int { 99 }
    func getY() -> String { "subY" }
}

struct ImplSeq: MySeq {
    var seqName: String { "seq3" }
    func makeIterator() -> IndexingIterator<[Int]> { [1, 2, 3].makeIterator() }
}

actor MyActor: Hashable, Error, P {
    let id: Int
    init(_ id: Int) { self.id = id }
    nonisolated static func == (lhs: MyActor, rhs: MyActor) -> Bool { lhs.id == rhs.id }
    nonisolated func hash(into hasher: inout Hasher) { hasher.combine(id) }
    nonisolated func pv() -> Int { id * 10 }
}

final class MyObj: NSObject, NSCopying, P, @unchecked Sendable {
    let n: Int
    init(_ n: Int) { self.n = n }
    func copy(with zone: NSZone? = nil) -> Any { MyObj(n) }
    func pv() -> Int { n * 3 }
}

func run() {
    let a = ImplA(), b = ImplB(), y = ImplY(), s = ImplSeq()
    let box = Box(c1: a, c2: a, c3: b, c4: y, c5: s)
    print(readBox(box))
    print(genericType(Int.self) == (any PA<Int> & SubA).self,
          pairType(String.self, Int.self) == (any PB<Int, String> & SubB).self,
          seqType(Int.self) == (any Sequence<Int> & MySeq).self)
    let act = MyActor(5), obj = MyObj(7)
    let h = Holder()
    h.a = act; h.b = act; h.c = obj; h.d = obj; h.e = obj; h.f = act
    let sh = SHolder(a: act, d: obj)
    print(holderType() == Holder.self, sholderType() == SHolder.self)
    print(takeA(act) == act.hashValue, takeC(obj), takeD(act), takeE(obj))
    print(h.d?.pv() ?? -1, h.e?.pv() ?? -1, h.f?.pv() ?? -1, sh.d?.pv() ?? -1)
    print(Mirror(reflecting: box).children.count, Mirror(reflecting: h).children.count, Mirror(reflecting: sh).children.count)
}
run()
