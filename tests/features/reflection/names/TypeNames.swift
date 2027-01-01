struct N32 { struct I<T> { enum K { case a }; class C {} } }
extension N32.I where T == Int { struct X {} }
protocol Q32 { associatedtype A }; protocol R32 {}
extension Array { struct Ext {} }
class Cl32: R32 {}
struct NC32: ~Copyable {}
func runTypeNames() {
    let ts: [Any.Type] = [N32.self, N32.I<Int>.self, N32.I<String>.K.self, N32.I<Cl32>.C.self, N32.I<Int>.X.self, [Int].Ext.self, (any R32).self, (any Q32).self, (any R32 & Sendable).self, (R32 & AnyObject).self, (Cl32 & R32).self, Any.self, AnyObject.self, (any Error).self, (any Q32).Type.self, (Any).Type.self, N32.Type.self, N32.Type.Type.self,
        (Int, x: String).self, Void.self, (() -> Void).self, ((Int, inout String) async throws -> [Int]?).self, (@Sendable (Int) -> Void).self, (@MainActor () -> Void).self, (@convention(c) (Int) -> Int).self, (@convention(block) () -> Void).self, ((@escaping () -> Void) -> Void).self, [String: Set<Int?>].self, Int???.self, UnsafePointer<N32>.self, Optional<any R32>.self, (any R32.Type).self]
    for t in ts { print(t, "|", String(reflecting: t)) }
}
