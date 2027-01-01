protocol Source {
    associatedtype Value
    associatedtype Failure: Error
}
struct Container<Value, Failure: Error>: Source {
    let value: Value
}
struct Lazy<Input: Source>: Source {
    typealias Value = Input.Value
    typealias Failure = Input.Failure
    let make: () -> Input
}
extension Source {
    func finish() -> Pair<Value, Failure> { Pair() }
}
struct Pair<A, B> {}
func consume(_ input: [Int]) -> Pair<[Int]?, Never> {
    Lazy { Container(value: input) }.finish()
}
print(type(of: consume([2])) == Pair<[Int]?, Never>.self)
