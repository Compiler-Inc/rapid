public struct TrackedValue: ~Copyable {
    public var number: Int
    public init(_ number: Int) { self.number = number }
    deinit {}
}

public struct ConcreteBox: ~Copyable {
    public let pointer: UnsafeMutablePointer<TrackedValue>
    public var value: TrackedValue {
        unsafeAddress { UnsafePointer(pointer) }
        unsafeMutableAddress { pointer }
    }
}

public struct GenericBox<Value: ~Copyable>: ~Copyable {
    public let pointer: UnsafeMutablePointer<Value>
    public var value: Value {
        unsafeAddress { UnsafePointer(pointer) }
        unsafeMutableAddress { pointer }
    }
}

public func takePointee(_ pointer: UnsafePointer<TrackedValue>) -> TrackedValue {
    pointer.pointee
}

public func takeConcrete(_ box: borrowing ConcreteBox) -> TrackedValue {
    box.value
}

public func takeGeneric<T: ~Copyable>(_ box: borrowing GenericBox<T>) -> T {
    box.value
}
