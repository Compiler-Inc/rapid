class Sy: K0 { override init() { super.init() }; convenience init(z: Int) { self.init() }; init(a: String) { super.init() }; init(b: Int) { super.init() }; init(_ a: Int) { super.init() }; init(_ a: String) {}; init(a: Int, b: Int) {} }
class K0 { init() {} }
class Sz: Sy { var q = 1 }
class Tz: Sz { var zz = 1; func a() {} }
class X { init() {}; init(b: Int) {} }
class Y: X { override convenience init() { self.init(a: 1) }; init(a: Int) { super.init() }; override required init(b: Int) { super.init() } }
class Y2: Y { override required init(b: Int) { super.init(b: b) } }
class Q0 { init(c: Int) {} }
class Q1: Q0 { convenience override init(c: Int) { self.init() }; init() { super.init(c: 1) }; convenience init(z: Int) { self.init() } }
class Q2: Q1 { }
class R0 { init() {}; init(a: Int) {}; @available(*, unavailable) init(u: Int) {} }
class R1: R0 { init(d: Int) { super.init() } }
class R2: R1 { init(e: Int) { super.init(d: e) } }
@available(*, unavailable) class U0 { init(v: Int) {}; @available(*, unavailable) init(u: Int) {} }
@available(*, unavailable) class U1: U0 { init(i: Int) { super.init(v: 1) } }
@available(*, unavailable) class U2: U0 {}
