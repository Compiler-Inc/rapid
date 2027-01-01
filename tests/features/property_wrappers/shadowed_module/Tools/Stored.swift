@propertyWrapper public struct Stored<Element: Decodable>: Decodable {
    public var wrappedValue: Element
    public init(wrappedValue: Element, key: Int) { self.wrappedValue = wrappedValue }
}
