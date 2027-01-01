/// A T that is given Self, or a value of the type Self, is the class of the object and not the class that is written here.
class Doc: Numbered, @unchecked Sendable {
    var n: Int
    required init(_ n: Int) { self.n = n }
    func twin() -> Self { Self(n) }
    static func find(_ n: Int) -> Self? { n > 0 ? Self(n) : nil }
    static func own() -> String { says(Self.self) + " " + says(self) + " " + says(Self(1)) }
    func form1() -> String { Store().make(Self.self).n.description + "\(type(of: Store().make(Self.self)))" }
    func form2() -> String { let d = Store().make(Self.self); return says(d) + "\(type(of: d))" }
    func form3() -> String { let d: Doc = Store().make(Self.self); return says(d) + "\(type(of: d))" }
    func form4() -> String { says(Store().same(Self.self)) }
    func form5() -> String { says(Store().pair(Self.self, self)) }
    func form6() -> String { says(Store().list(Self.self, Self.self)) }
    func form7() -> String { Store().maybe(Self.self) }
    func form8() -> String { Store().maybe(Self(1)) }
    func form9() -> String { Store()[Self.self] }
    func form10() -> String { named(of: Self.self, 3) }
    func form11() -> String { var s = Store(); s.add(Self.self); s.add(Self(2)); s.add(self); return s.log.joined(separator: ",") }
    func form12() -> String { String(describing: Self.self) + String(reflecting: Self.self) }
    func form13() -> String { "\(Self.self) \(ObjectIdentifier(Self.self) == ObjectIdentifier(type(of: self)))" }
    func form14() -> String { let a: Any = Store().list(Self.self); return "\(type(of: a))" }
    func form15() -> String { let a: [Any.Type] = [Self.self, Int.self]; return "\(a)" + says(a) }
    func form16() -> String { let t: Doc.Type = Self.self; return says(t) + says(Store().same(t)) }
    func form17() -> String { let a = [Self.self, Doc.self]; return says(a) }
    func form18() -> String { let a = ["k": Self(1)]; return says(a) }
    func form19() -> String { let a = n > 0 ? Self.self : nil; return says(a) }
    func form20() -> String { let a = n > 0 ? Self.self : Doc.self; return says(a) }
    func form21() -> String { let a = (Self.self, 1); return says(a) + says(a.0) }
    func form22() -> String { var a = [Self](); a.append(Self(3)); return says(a) + says(a.first) + says(a[0]) }
    func form23() -> String { let a: Self? = Self(1); if let a { return says(a) }; return "" }
    func form24() -> String { guard let me = self as? Self else { return "no" }; return says(me) }
    func form25() -> String { if let a = Self.find(1) { return says(a) }; return "" }
    func form26() -> String { says(Self.find(1)?.n) + says(Self.find(1)) }
    func form27() -> String { (Self.self == Doc.self).description + (Self.self === type(of: self)).description }
    func form28() -> String { says(Self(4).twin()) + says(twin()) + says(self.twin()) }
    func form29() -> String { Set([1]).map { _ in says(self) }.joined() }
    func form30() -> String { let t = Self.self; let f = { says(t) }; return f() }
    func form31() -> String { let f = { [weak self] in says(Self.self) + (self == nil ? "" : "s") }; return f() }
    func form32() -> String { let f = { says(Self.self) + says(self) }; let g = { f() + named(of: Self.self) }; return g() }
    func form33() -> String { func g(_ k: Int) -> String { k == 0 ? says(Self.self) : g(k - 1) }; return g(3) }
    func form34() -> String { let f: @Sendable () -> String = { says(Self.self) }; return f() }
    func form35() -> String { [3, 1].sorted { a, b in says(Self.self) == "x" || a < b }.map { "\($0)\(says([Self]()))" }.joined() }
    func form36() -> String { let t = Self.self; var s = 0; for i in 0..<9 { s += [i, i * 2].map { $0 + s }.reduce(0, +) % 7 }; return says(t) + "\(s)" + says(Self(s)) }
    func later() async -> String { let t = Self.self; await pause(); let s = says(t); await pause(); return s + " " + says(Self.self) }
    func inClosure() async -> String { let f = { () async -> String in await pause(); return says(Self.self) + " " + says(Self(2)) }; return await f() }
    func inTask() -> Task<String, Never> { let t = Self.self; return Task { await pause(); return says(t) + " " + says(Self.self) } }
}
class Page: Doc, @unchecked Sendable {}
