@propertyWrapper struct Boxed<Value> {
    var wrappedValue: Value { value }
    private let value: Value
    var made: String

    @available(*, unavailable, message: "only for objects")
    init(wrappedValue: Value) { fatalError() }
}

extension Boxed where Value: AnyObject {
    init(wrappedValue: Value) {
        value = wrappedValue
        made = "of an object"
    }
}

/* Its only init for a value stands in an extension. */
@propertyWrapper struct Outside<Value> {
    var wrappedValue: Value
    var made: String
    private init(value: Value, made: String) { wrappedValue = value; self.made = made }
}

extension Outside where Value: AnyObject {
    init(wrappedValue: Value) { self.init(value: wrappedValue, made: "in an extension") }
}
