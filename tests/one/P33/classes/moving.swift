import Foundation

final class LateURL { var n: Int = 3; var u: URL; var s: String = "tail"; init(u: URL) { self.u = u } }
class LateDate { var x: Date = Date(timeIntervalSince1970: 0); func f() -> String { "late" } }
class OnLate: LateDate { var d: Date?; var after: Int = 6; override func f() -> String { "on " + super.f() } }
class OnLatePlain: OnLate { var k: Int8 = 7; var name: String = "plain" }
class Early { var n: Int = 4; var t: String = "early" }
class LateOnEarly: Early { var b: Bool = true; var id: UUID = UUID(uuidString: "00000000-0000-0000-0000-000000000002")!; var z: Int16 = 8 }
class LateObject: NSObject { var n: Int = 9; var u: UUID = UUID(uuidString: "00000000-0000-0000-0000-000000000003")!; var m: Int = 10 }
class LateFirst: NSObject { var d: Date = Date(timeIntervalSince1970: 1); var no: () = (); var s: String = "first" }
final class UnderLate: LateObject { var extra: String = "extra"; var link: URL?; @objc func say() -> String { extra } }
class LateNested: NSObject { var h: HasURL?; var e: OneDate = .always; var more: [Date] = [] ; var gone = Leaving(30) }
actor LateActor { var at: Date = Date(timeIntervalSince1970: 2); var n = 11; func next() -> Int { n += 1; return n } }
class LateBox<T> { var at: Date = Date(timeIntervalSince1970: 3); var t: T?; var n: Int = 12 }
class LateBoxObject<T>: NSObject { var i: Int = 13; var at: Date = Date(timeIntervalSince1970: 4); var t: T? }
class LateGenericUnder<T>: LateObject { var x: Int = 15; var t: T?; var d: Date = Date(timeIntervalSince1970: 6) }
class LateNothing: LateDate {}
class LateNothingObject: LateObject { var no: () = () }
private class LateHidden { var at: Date = Date(timeIntervalSince1970: 5); var n: Int = 14 }

func moving() {
    let l = LateURL(u: URL(string: "https://example.com/late")!); print(l.n, l.u, l.s, size(of: LateURL.self))
    let o = OnLatePlain(); o.d = Date(timeIntervalSince1970: 7); print(o.x, o.d!, o.after, o.k, o.name, o.f(), size(of: OnLatePlain.self))
    let p: LateDate = OnLate(); print(p.x, p.f(), (p as! OnLate).after)
    let e = LateOnEarly(); e.z += 1; print(e.n, e.t, e.b, e.id, e.z, size(of: LateOnEarly.self))
    let u = UnderLate(); u.link = URL(string: "https://example.com/under"); print(u.n, u.u, u.m, u.extra, u.link!, size(of: UnderLate.self))
    print(u.perform(NSSelectorFromString("say"))!.takeUnretainedValue(), NSStringFromClass(UnderLate.self), u.isKind(of: LateObject.self))
    let f = LateFirst(); f.s += "!"; print(f.d, f.no, f.s, size(of: LateFirst.self))
    let n = LateNested(); n.h = HasURL(u: l.u, n: 1, s: "nested"); n.more.append(f.d); print(n.h!, n.e, n.more, n.gone.n)
    let made = (NSClassFromString("M.LateObject") as! NSObject.Type).init() as! LateObject; print(made.n, made.u, made.m)
    print(type(of: LateActor()), size(of: LateActor.self))
    let b = LateBox<String>(); b.t = "t"; print(b.at, b.t!, b.n, size(of: LateBox<Int8>.self))
    let q = LateBoxObject<Leaving>(); q.t = Leaving(31); print(q.i, q.at, q.t!.n, size(of: LateBoxObject<Int>.self))
    let g = LateGenericUnder<Leaving>(); g.t = Leaving(32); print(g.n, g.m, g.x, g.t!.n, g.d, size(of: LateGenericUnder<Int>.self), LateNothing().x, LateNothingObject().m)
    let h = LateHidden(); h.n += 1; print(h.at, h.n)
}
