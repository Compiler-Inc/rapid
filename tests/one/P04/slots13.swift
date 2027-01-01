@available(*, unavailable) class U0 { init(v: Int) {}; @available(*, unavailable) init(u: Int) {} }
@available(*, unavailable) class U2: U0 {}
@available(*, unavailable) class U3: U2 {}
@available(*, unavailable) class U4: U3 { override init(v: Int) { super.init(v: v) } }
@available(*, unavailable) class U5: U3 { init(w: Int) { super.init(v: w) } }
@available(*, unavailable) class U6: U5 {}
@available(*, unavailable) class U7: U5 { init(x: Int) { super.init(w: x) } }
class V0 { init() {}; init(a: Int) {} }
class V1: V0 { init(b: Int) { super.init() } }
class V2: V1 { init() { super.init(b: 1) } }
class V3: V1 {}
class V4: V3 { init(c: Int) { super.init(b: c) } }
