protocol Payload {
    associatedtype Value
    var wrappedValue: Value { get }
}

struct Envelope<T> {
    let stored: T
    @_disfavoredOverload var value: T { stored }
}

extension Envelope where T: Payload {
    var value: T.Value { value.wrappedValue }
}

struct Item: Payload { let wrappedValue: Int }

let envelope = Envelope(stored: Item(wrappedValue: 7))
let inner: Item = envelope.value
let number: Int = envelope.value
print(inner.wrappedValue, number)
