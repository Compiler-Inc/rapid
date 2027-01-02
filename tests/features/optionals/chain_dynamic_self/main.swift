class Parent {
    var same: Self { self }
    var present: Self? { self }
    var missing: Self? { nil }
}
final class Child: Parent { var n: Int { 18 } }

func pick(_ x: Child?) -> Child? { x?.same }
func present(_ x: Child?) -> Child? { x?.present }

let x = Child()
print(pick(nil) == nil, pick(x) === x)
print(present(nil) == nil, present(x) === x)
print(pick(x)?.n ?? -1, pick(nil)?.n ?? -1)
print(pick(x)?.missing == nil, present(x)?.same === x)
