public protocol Source: AnyObject {}
public protocol Entity: Source {}
@propertyWrapper public final class Slot<Owner: Source, Value> {
    public var wrappedValue: Value
    public var projectedValue: Slot<Owner, Value> { self }
    public init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}
extension Source {
    public typealias Cell<Value> = Slot<Self, Value>
}
