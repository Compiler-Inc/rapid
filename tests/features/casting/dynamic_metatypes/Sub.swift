protocol P { static var k: Int { get } }; struct S: P { static let k = 1 }; class C: P { class var k: Int { 2 } }; final class D: C { override class var k: Int { 3 } }
func k(_ t: Any.Type) -> Int { (t as? any P.Type)?.k ?? 0 }
func cls(_ t: Any.Type) -> Bool { t is AnyClass }
func toC(_ t: Any.Type) -> C.Type? { t as? C.Type }
func down(_ t: C.Type) -> D.Type? { t as? D.Type }
func anyMeta(_ x: Any) -> Any.Type? { x as? Any.Type }
func sMeta(_ x: Any) -> S.Type? { x as? S.Type }
func up(_ t: C.Type) -> any P.Type { t }
func ts() -> [Any.Type] { [S.self, C.self, D.self, Int.self] }
