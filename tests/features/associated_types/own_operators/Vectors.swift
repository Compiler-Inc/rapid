protocol V1 { var x: Int { get }; init(_ x: Int) }
extension V1 {
    static prefix func - (a: Self) -> Self { Self(-a.x) }
}
struct I1: V1 { var x: Int; init(_ x: Int) { self.x = x } }
protocol V2 { var x: Int { get }; init(_ x: Int); static prefix func - (a: Self) -> Self }
struct I2: V2 { var x: Int; init(_ x: Int) { self.x = x }; static prefix func - (a: I2) -> I2 { I2(-a.x) } }
protocol V3 { associatedtype N; var x: Int { get }; init(_ x: Int) }
extension V3 {
    static prefix func - (a: Self) -> Self { Self(-a.x) }
}
struct I3: V3 { typealias N = Int; var x: Int; init(_ x: Int) { self.x = x } }
protocol V4 { var x: Int { get }; init(_ x: Int) }
extension V4 {
    static func * (a: Self, b: Int) -> Self { Self(a.x * b) }
}
struct I4: V4 { var x: Int; init(_ x: Int) { self.x = x } }
protocol V5 { associatedtype N; var x: N { get }; init(_ x: N) }
extension V5 {
    static func * (a: Self, b: N) -> Self { Self(b) }
}
struct I5: V5 { var x: Int; init(_ x: Int) { self.x = x } }
protocol V6 { associatedtype N: SignedNumeric; var x: N { get }; init(_ x: N) }
extension V6 {
    static func * (a: Self, b: N) -> Self { Self(a.x * b) }
}
struct I6: V6 { var x: Int; init(_ x: Int) { self.x = x } }
