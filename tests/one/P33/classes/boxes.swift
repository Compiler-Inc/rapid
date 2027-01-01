import Foundation

class Slot<T> {
    var value: T
    var count: Int = 0
    init(_ v: T) { value = v }
    func get() -> T { count += 1; return value }
}
final class Even<T> {
    var a: Int32 = 1
    var b: String = "b"
    var nothing: () = ()
    init() {}
    func text() -> String { "\(a)\(b) \(T.self)" }
}
final class Pairing<A, B: AnyObject> {
    var b: B
    var a: A?
    weak var w: B?
    init(_ b: B) { self.b = b; w = b }
}
class ListSlot<U>: Slot<[U]> {
    var more: U?
    var tail: String = "tail"
    override func get() -> [U] { value + value }
    func ownCount() -> Int { count }
}
class Bottom { var r: String = "r"; func f() -> String { "bottom" } ; init() {} ; deinit { print("bottom gone") } }
class OnBottom<T>: Bottom { var e: Int = 5; var list: [T] = []; override func f() -> String { "on \(T.self) \(e) \(list.count)" } }
class FixedUp<T>: Even2<T> { var x: Int = 7 }
class Even2<T> { var a: Int8 = 4; init() {} }
class NoFields<T> { init() {} ; func name() -> String { "\(T.self)" } }
class NoFields2<T>: NoFields<[T]> {}
class Spread<T>: Slot<Int8> { var no: () = (); var d: Int8 = 2; var e: Int16 = 3; var t: T? }
struct Shell<T> {
    final class In { var t: T; init(t: T) { self.t = t } }
    final class Both<U: Hashable> { var d: [U: T] = [:]; var v: (T, Int)?; init() {} }
}
final class Four<A, B, C, D: Collection> where D.Element == A { var a: A?; var b: B?; var c: C?; var d: D?; init() {} }
actor Desk<T> { var v: T; var n = 1; init(_ v: T) { self.v = v } ; func add() -> Int { n += 1; return n } }
private final class Quiet<T> { var t: T?; init(_ t: T) { self.t = t } ; func g() -> String { "\(t!)" } }
final class Grip<T: AnyObject> {
    weak var w: T?; unowned var u: T; unowned(unsafe) var v: T; let c: () -> T
    init(_ t: T) { u = t; v = t; c = { t }; w = t }
}

class Under<T>: NSObject { var no: () = (); var a: Int = 1; var v: T?; var z: Int = 2 }
class UnderFixed<T>: NSObject { var no: () = (); var a: Int = 1; var b: String = "ub" }
class UnderMore<T>: UnderFixed<T> { var c: Int = 3; var d: T? }
class UnderInt<T>: UnderMore<Int> { var h: Int = 4; var s: String = "us" }
class UnderSome<T>: UnderFixed<T> { var x: Int = 6 }
class UnderFirst<T>: NSObject { var v: T?; var i: Int = 8 }
class UnderNone<T>: NSObject { func same(_ other: Any) -> Bool { other is UnderNone<T> } }

class Airy { var no: () = (); var a: Int8 = 1; var none: () = (); var b: Int = 2; init() {} }
class AiryUnder: NSObject { var no: () = (); var a: Int8 = 1; var none: () = (); var b: Int = 2 }
final class Leaving { let n: Int; init(_ n: Int) { self.n = n } ; deinit { print("gone \(n)") } }

func size(of c: AnyClass) -> Int { class_getInstanceSize(c) }
func boxes() {
    let y = Airy(), z = AiryUnder(); print(y.a, y.b, z.a, z.b, size(of: Airy.self), size(of: AiryUnder.self))
    let s = Slot(Leaving(1)); print(s.get().n, s.count, size(of: Slot<Int8>.self), size(of: Slot<String>.self))
    print(Even<Int>().text(), size(of: Even<Int>.self))
    let p = Pairing<String, Leaving>(Leaving(2)); p.a = "pa"; print(p.a!, p.b.n, p.w!.n)
    let l = ListSlot<String>(["x"]); l.more = "m"; print(l.get(), l.ownCount(), l.more!, l.tail, (l as Slot<[String]>).get())
    let o = OnBottom<Leaving>(); o.list = [Leaving(3), Leaving(4)]; print(o.f(), o.r, (o as Bottom).f())
    print(FixedUp<Int>().x, FixedUp<Int>().a, NoFields2<Int>().name())
    let sp = Spread<Leaving>(9); sp.t = Leaving(5); print(sp.value, sp.d, sp.e, sp.t!.n, size(of: Spread<Int>.self))
    print(Shell<Int>.In(t: 4).t); let b = Shell<Leaving>.Both<String>(); b.d["k"] = Leaving(6); b.v = (Leaving(7), 1); print(b.d["k"]!.n, b.v!.0.n)
    let f = Four<Int, String, Leaving, [Int]>(); f.c = Leaving(8); f.d = [1, 2]; f.b = "fb"; print(f.d!, f.b!, f.c!.n, f.a as Any)
    print(Quiet(12).g()); let k = Leaving(9); let h = Grip(k); withExtendedLifetime(k) { print(h.w!.n, h.u.n, h.v.n, h.c().n) }
    print(size(of: Desk<Int>.self), String(describing: type(of: Desk("d"))))
}
func boxesUnderObjects() {
    let u = Under<Leaving>(); u.v = Leaving(10); print(u.a, u.v!.n, u.z, u.isEqual(u), size(of: Under<String>.self))
    let m = UnderMore<Leaving>(); m.d = Leaving(11); m.b += "!"; print(m.a, m.b, m.c, m.d!.n)
    let i = UnderInt<String>(); i.d = 5; i.s += "?"; print(i.a, i.b, i.c, i.d!, i.h, i.s, size(of: UnderInt<Int>.self))
    let x = UnderSome<Int>(); print(x.a, x.b, x.x); let f = UnderFirst<Leaving>(); f.v = Leaving(12); print(f.v!.n, f.i)
    print(UnderNone<Int>().same(UnderNone<Int>()), UnderNone<Int>().same(UnderNone<Bool>()), NSStringFromClass(UnderNone<Int>.self).hasPrefix("_TtGC1M9UnderNone"))
}
