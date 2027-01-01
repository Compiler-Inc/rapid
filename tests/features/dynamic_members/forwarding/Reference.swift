@dynamicMemberLookup
struct Reference<Value> {
    let get: () -> Value
    let set: (Value) -> Void

    var value: Value {
        get { get() }
        nonmutating set { set(newValue) }
    }

    subscript<Part>(dynamicMember path: WritableKeyPath<Value, Part>) -> Reference<Part> {
        Reference<Part>(get: { value[keyPath: path] }, set: { value[keyPath: path] = $0 })
    }
}

@propertyWrapper
struct Stored<Value> {
    final class Box { var value: Value; init(_ value: Value) { self.value = value } }
    let box: Box
    init(wrappedValue: Value) { box = Box(wrappedValue) }
    var wrappedValue: Value {
        get { box.value }
        nonmutating set { box.value = newValue }
    }
    var projectedValue: Reference<Value> {
        let box = box
        return Reference(get: { box.value }, set: { box.value = $0 })
    }
}
