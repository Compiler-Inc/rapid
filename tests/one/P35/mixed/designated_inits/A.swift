import Foundation

class Base {
    let n: Int
    init(n: Int) { self.n = n }
    init() { n = 0 }
    init?(text: String) { guard let n = Int(text) else { return nil }; self.n = n }
    init(risky: Int) throws { if risky < 0 { throw Bad.low }; n = risky }
    required init(code: String) { n = code.count }
    convenience init(number: Int) { self.init(n: number + 100) }
}
enum Bad: Error { case low }

class Sub: Base {
    var k = 1
    convenience init(k: Int) { self.init(n: k * 2); self.k = k }
    convenience init(both: Int) { self.init(); k = both }
    convenience init?(maybe: String) { self.init(text: maybe); k = 7 }
    convenience init(tried: Int) throws { try self.init(risky: tried); k = 8 }
    convenience init(far: Int) { self.init(number: far); k = 9 }
}
final class Low: Sub { var z = "z" }

class Pile<E>: Base { var items: [E] = [] }
final class Names: Pile<String> {
    convenience init(all: [String]) { self.init(n: all.count); items = all }
}

class Obj: NSObject {
    var w = [1]
    convenience init(w: Int) { self.init(); self.w = [w] }
    @objc convenience init(twice: Int) { self.init(w: twice); w += w }
}
final class Obj2: Obj { var v = "v" }

func show(_ s: Low) { print(s.n, s.k, s.z, type(of: s)) }
func showAny(_ s: Sub?) { print(s?.n ?? -1, s?.k ?? -1, s.map { "\(type(of: $0))" } ?? "none") }

func run() {
    print(Sub(k: 4).n, Sub(both: 3).k)
    show(Low(k: 5))
    show(.init(n: 6))
    show(.init(number: 6))
    show(Low.init(both: 2))
    let low: Low = .init()
    show(low)
    show(.init(code: "four"))
    showAny(.init(text: "12"))
    showAny(Low(maybe: "13"))
    showAny(Low(maybe: "x"))
    showAny(try? .init(risky: 3))
    showAny(try? Low(tried: 4))
    showAny(try? Low(tried: -4))
    showAny(Low(far: 1))
    let names = Names(all: ["a", "b"])
    print(names.n, names.items, Names(number: 1).n, type(of: names))
    let pile: Pile<Int> = .init(n: 3)
    print(pile.n, pile.items, type(of: pile))
    print(Obj(w: 3).w, Obj2(w: 8).w, Obj2(w: 8).v, Obj2().v, Obj2(twice: 2).w)
}
