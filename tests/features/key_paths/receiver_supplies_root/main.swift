protocol Column { associatedtype Value }
struct Field: Column { typealias Value = Int? }
struct Row { let number: Field }
struct Edit<Root> {
    func set<F: Column>(_ path: KeyPath<Root, F>, to value: F.Value) -> F.Value { value }
}
let edit = Edit<Row>()
let first = edit.set(\.number, to: 3)
let second = edit.set(\.number, to: nil)
print(first ?? 0, second ?? 0)
