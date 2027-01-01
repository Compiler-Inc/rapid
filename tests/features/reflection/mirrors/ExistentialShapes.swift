protocol P6<A, B> { associatedtype A; associatedtype B }
struct S6: P6 { typealias A = Int; typealias B = String }
func t6<T>(_: T.Type) -> String { "\(T.self) | \(String(reflecting: T.self))" }
func runExistentialShapes() { print(t6((any P6<Int, String>).self)); print(t6([any P6<Int, String>].self)); print(t6((any P6<Int, String>).Type.self)); print(t6((any Collection<Int>).self)); print(S6() is any P6<Int, String>, S6() is any P6<Int, Int>, [1] is any Collection<Int>, [1] is any Collection<String>); let x: any P6<Int, String> = S6(); print(x, type(of: x)); print(Mirror(reflecting: ["k": x]).children.count) }
