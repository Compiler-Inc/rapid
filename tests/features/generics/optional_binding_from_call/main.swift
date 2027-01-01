struct Box<T> {
    let value: T
    func map<U>(_ f: (T) -> U) -> Box<U> { Box<U>(value: f(value)) }
}
struct Record { let name: String? }
func matches<T: Equatable>(_ box: Box<T>, _ value: T) -> Bool {
    box.value == value
}
func check(_ data: Box<Record>, _ name: String) -> Bool {
    matches(data.map { $0.name }, name)
}
print(check(Box(value: Record(name: "hi")), "hi"))
print(check(Box(value: Record(name: nil)), "hi"))
func empty<T>() -> Box<T?> { Box(value: nil) }
func accepts<T>(_ box: Box<T?>, _ value: T) -> Bool { box.value == nil }
print(accepts(empty(), 5))
