import Foundation

class IntSlot: Slot<Int> { var extra: Int8 = 5; override func get() -> Int { super.get() + 100 } }
class IntSlotMore: IntSlot { var name: String = "more" }
class URLSlot: Slot<URL> { var note: String = "note" }
class LeavingList: ListSlot<Leaving> { var held: Leaving = Leaving(40) }
class IntUnderBottom: OnBottom<Int> { var d: String = "d" }
class IntUnderBottom2: IntUnderBottom { var y: Int = 41; override func f() -> String { "bottom2 " + super.f() } }
class NoFieldsInt: NoFields<Int> {}
final class DatedSlot: Slot<String> { var at: Date = Date(timeIntervalSince1970: 8); weak var w: Leaving?; unowned var u: Leaving
    init(u: Leaving) { self.u = u; super.init("dated") } }
class ObjectInt: UnderMore<Int> { var s: String = "s"; var k: Int8 = 42; @objc func hi() -> String { "hi \(k)" } }
class ObjectInt2: ObjectInt { var q: String = "q"; @objc override func hi() -> String { super.hi() + "2" } }
class ObjectPlain: UnderNone<Bool> {}
@objc(NamedInt) class ObjectNamed: UnderNone<Int> { var x: Int = 43 }
class ObjectLate: LateBoxObject<String> { var after: Leaving = Leaving(44); var z: Int = 45 }
private class LinkedHidden: Slot<Int8> { var n: Int = 46 }

func linked() {
    let i = IntSlotMore(1); print(i.get(), i.count, i.extra, i.name, size(of: IntSlot.self), (i as Slot<Int>).get(), i is IntSlot)
    let u = URLSlot(URL(string: "https://example.com/linked")!); print(u.get(), u.note, u.count, size(of: URLSlot.self))
    let l = LeavingList([Leaving(47)]); l.more = Leaving(48); print(l.get().count, l.held.n, l.more!.n, l.tail)
    let b = IntUnderBottom2(); print(b.f(), b.d, b.y, b.r, (b as Bottom).f(), size(of: IntUnderBottom2.self)); print(NoFieldsInt().name())
    let k = Leaving(49), d = DatedSlot(u: k); d.w = k; withExtendedLifetime(k) { print(d.get(), d.at, d.w!.n, d.u.n) }
    let o = ObjectInt2(); o.d = 3; print(o.a, o.b, o.c, o.d!, o.s, o.k, o.q, o.hi(), size(of: ObjectInt2.self), NSStringFromClass(ObjectInt.self))
    print(o.perform(NSSelectorFromString("hi"))!.takeUnretainedValue(), o.isKind(of: UnderMore<Int>.self), ObjectPlain().same(ObjectPlain()))
    let n = (ObjectNamed.self as NSObject.Type).init() as! ObjectNamed; print(n.x, NSStringFromClass(ObjectNamed.self))
    let e = ObjectLate(); e.t = "t"; print(e.i, e.at, e.t!, e.after.n, e.z, size(of: ObjectLate.self))
    print(LinkedHidden(4).get(), LinkedHidden(4).n)
}
