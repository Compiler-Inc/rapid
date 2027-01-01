class Store<Value> {
    let value: Value
    let note: String
    init<Input>(_ input: Input, note: String = "ok", transform: (Input) -> Value) {
        self.note = note
        value = transform(input)
    }
}

class List<T>: Store<[T]> {}
final class Count: Store<Int> {}
final class Integers: List<Int> {}

class Group<T>: Store<[T]> {
    init<Items: Sequence>(_ items: Items) where Items.Element == T {
        super.init(items) { Array($0) }
    }
}

let numbers = List<Int>("abc") { [$0.count] }
let count = Count(["a", "b"]) { $0.count }
let nested = Integers("hello") { [$0.count] }
let custom = Group<Int>([4, 5])
print(numbers.value, count.value, nested.value, custom.value)
print(numbers.note, count.note, nested.note, custom.note)
