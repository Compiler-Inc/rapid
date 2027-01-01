protocol P2: AnyObject {}; final class A2: P2 { var a = 1 }; final class R2 { weak var w: (any P2)?; unowned var n: any P2; init(_ x: A2) { n = x; w = x } }
nonisolated(unsafe) let keep2 = A2()
func valuesClassExistRefs() -> [Any] { [R2(keep2)] }
func typesClassExistRefs() -> [Any.Type] { [R2.self] }
