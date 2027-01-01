@propertyWrapper
public struct Switch<Value> {
    public var wrappedValue: Value
    public init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}
extension Switch where Value == Bool {
    public init(wrappedValue: Bool, inverted: Bool = false) {
        self.wrappedValue = wrappedValue != inverted
    }
}
