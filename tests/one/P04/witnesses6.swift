protocol P { func f(); func g(); @available(iOS 99, *) func h(); var v: Int { get } }
extension P { func f() {}; func g() {}; func h() {}; var v: Int { 1 } }
struct S1: P { @available(iOS 99, *) func f() {}; @available(macOS 99, *) func g() {}; @available(iOS 99, *) func h() {}; @available(iOS, introduced: 26.0.1) var v: Int { 2 } }
struct S2: P { @available(iOS 26, *) func f() {}; @available(iOS, introduced: 17, deprecated: 99) func g() {}; func h() {}; @available(iOS 17, *) @available(iOS 99, *) var v: Int { 2 } }
@available(iOS 99, *) struct S3: P { @available(iOS 99, *) func f() {}; func g() {}; @available(iOS 100, *) func h() {}; @available(iOS 99.1, *) var v: Int { 2 } }
struct S4 { @available(iOS 99, *) func f() {}; @available(iOS 100, *) func g() {} }
@available(iOS 99, *) extension S4: P {}
@available(iOS 99, *) extension S4 { func h() {}; var v: Int { 2 } }
struct S5: P {}
@available(iOS 99, *) extension S5 { func f() {} }
extension S5 { @available(iOS 99, *) func g() {}; func h() {} }
class C1 { func f() {}; @available(iOS 99, *) func g() {}; @available(iOS 99, *) func h() {} }
class C2: C1, P {}
protocol Q: P {}
extension Q { @available(iOS 99, *) func f() {}; func g() {}; @available(iOS 99, *) func h() {} }
struct S6: Q {}
struct S7<T>: P { @available(iOS 99, *) func f() {}; func f<U>(_ u: U) {}; func g() {} }
protocol R { func r(_ x: Int); static func ** (a: Self, b: Self) -> Self; init(n: Int); subscript(i: Int) -> Int { get } }
infix operator **
extension R { static func ** (a: Self, b: Self) -> Self { a }; subscript(i: Int) -> Int { i } }
struct S8: R { func r<T>(_ x: T) {}; @available(iOS 99, *) func r(_ x: Int) {}; @available(iOS 99, *) static func ** (a: S8, b: S8) -> S8 { b }; init(n: Int) {}; @available(iOS 99, *) subscript(i: Int) -> Int { 0 } }
@available(iOS 99, *) protocol L { func l() }
@available(iOS 99, *) extension L { func l() {} }
struct S9 { @available(iOS 99, *) func l() {} }
struct S10 { @available(iOS 100, *) func l() {} }
@available(iOS 99, *) extension S9: L {}
@available(iOS 99, *) extension S10: L {}
