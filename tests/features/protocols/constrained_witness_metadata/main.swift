struct Box<T, U> {
    let value: T
    let other: U
}

protocol Receiver {
    associatedtype Input
    func take<T, U: Equatable>(_ value: T, _ other: U) -> Input where Input == Box<T, U>
}

extension Receiver {
    func take<T, U: Equatable>(_ value: T, _ other: U) -> Input where Input == Box<T, U> {
        Box(value: value, other: other)
    }
}

struct Outer<Element> {
    struct Inner: Receiver {
        typealias Input = Element
    }
}

func call<R: Receiver, T, U: Equatable>(_ r: R, _ value: T, _ other: U) -> U where R.Input == Box<T, U> {
    let result = r.take(value, other)
    precondition(result.other == other)
    return result.other
}

let first = Outer<Box<Int, String>>.Inner()
let second = Outer<Box<String, Int>>.Inner()
print(call(first, 42, "right"))
print(call(second, "left", 42))
