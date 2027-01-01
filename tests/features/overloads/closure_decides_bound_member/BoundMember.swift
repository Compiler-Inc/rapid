struct Producer<Value: Sendable>: Sendable {
    let item: Value
}

struct Unwrapped<T: Sendable>: Sendable {
    let item: T
}

extension Producer {
    func unwrap<T: Sendable>() -> Unwrapped<T> where Value == T? {
        Unwrapped(item: item!)
    }
}

func runProducer<Output: Sendable, Result: Sendable>(
    value: @autoclosure () -> Output,
    _ transform: (Producer<Output>) -> Result
) -> Result {
    transform(Producer(item: value()))
}

func testBoundMember() -> Int {
    let out = runProducer(value: .some(42)) {
        $0.unwrap()
    }
    return out.item
}
