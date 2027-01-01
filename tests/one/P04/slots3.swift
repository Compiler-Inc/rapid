class A0 { var x = 1 }
class A1: A0 { override init() { super.init() } }
class A2: A1 { init(q: Int) { super.init() } }
class A3: A2 { init(z: Int) { super.init(q: 1) } }
class A4: A3 {}
class B0 { init() {}; init(b: Int) {}; @available(*, unavailable) init(u: Int) {}; convenience init(c: Int) { self.init() } }
class B1: B0 { init(n: Int) { super.init() } }
class B2: B1 { init(m: Int) { super.init(n: 1) } }
class B3: B2 { override init(m: Int) { super.init(m: 1) } }
class B4: B0 {}
class B5: B4 { init(n: Int) { super.init() } }
class C0 { fileprivate init(f: Int) {}; private init(p: Int) {}; init(i: Int) {}; required init(r: Int) {} }
class C1: C0 { init() { super.init(i: 1) }; required init(r: Int) { super.init(i: 1) } }
class D0<T> { init(t: T) {}; init(a: [T]) {} ; func f(_ t: T) -> T { t } }
class D1<U>: D0<[U]> { init(u: U) { super.init(t: [u]) } }
class D2: D1<Int> { override func f(_ t: [Int]) -> [Int] { t }; init() { super.init(u: 1) } }
class D3: D2 { override func f(_ t: [Int]) -> [Int] { t } }
class E0 { init(x: Int) {}; init(x: String) {}; init?(y: Int) {} }
class E1: E0 { override init(x: String) { super.init(x: x) } }
class E2: E0 { override init(x: Int) { super.init(x: x) }; override init(y: Int) { super.init(x: y) } }
