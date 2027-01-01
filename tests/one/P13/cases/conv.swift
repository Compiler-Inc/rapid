class Base {}
class Derived: Base {}
protocol P {}
protocol Q {}
struct S: P, Q {}
func wrap(_ x: Int) -> Int?? { return x }
func again(_ x: Int?) -> Int?? { return x }
func mapTwo(_ x: Int?) -> Any?? { return x }
func mapOne(_ x: Int?) -> Any? { return x }
func toAny(_ x: Int) -> Any { return x }
func up(_ x: Derived) -> Base? { return x }
func upMap(_ x: Derived?) -> Base? { return x }
func list(_ x: [Derived]) -> [Base] { return x }
func erase(_ x: S) -> any P & Q { return x }
func narrow(_ x: any P & Q) -> any P { return x }
func meta(_ x: S.Type) -> any P.Type { return x }
func pair(_ x: (Int, Derived)) -> (Int?, Base) { return x }
func fn(_ x: @escaping (Base) -> Derived) -> (Derived) -> Base { return x }
func same(_ x: Int) -> Int { return x }
func hashable(_ x: Int) -> AnyHashable { return x }
func object(_ x: Derived) -> AnyObject { return x }
func classes(_ x: Derived.Type) -> Base.Type { return x }
func wrong(_ x: String) -> Int { return x }
