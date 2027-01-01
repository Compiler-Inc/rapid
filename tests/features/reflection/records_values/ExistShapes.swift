protocol P72<A, B> { associatedtype A; associatedtype B }; struct S72: P72 { typealias A = Int; typealias B = String }
struct H72 { var p: any P72<Int, String> = S72(); var c: any Collection<Int> = [1] }
func valuesExistShapes() -> [Any] { [H72()] }
func typesExistShapes() -> [Any.Type] { [(any P72<Int, String>).self, (any Collection<Int>).self, (any P72<Int, String>).Type.self, [any P72<Int, String>].self] }
