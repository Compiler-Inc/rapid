struct Value { let n: Int }
struct Box<T> { let value: T }
protocol Store { var entry: Value { get } }
typealias RootValue = Value
extension Store { typealias Value = RootValue }
struct Concrete: Store {
    var entry: Value { storage.value }
}
extension Concrete {
    var storage: Box<Value> { Box(value: Value(n: 12)) }
}
print(Concrete().entry.n)
