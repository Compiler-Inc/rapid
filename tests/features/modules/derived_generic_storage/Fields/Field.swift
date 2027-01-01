@propertyWrapper
public struct Field<Value: Decodable>: Decodable {
    public var wrappedValue: Value
    public init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
    public init<Element: Decodable>(wrappedValue: [Element], limit: Int) where Value == [Element] {
        self.wrappedValue = wrappedValue
    }
}
