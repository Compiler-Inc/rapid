nonisolated(unsafe) public var trackedDeinitCount = 0

public struct TrackedValue: ~Copyable {
    public var number: Int
    public init(_ number: Int) { self.number = number }
    deinit { trackedDeinitCount += 1 }
}

public struct PointerBox<Value: ~Copyable>: ~Copyable {
    public let pointer: UnsafeMutablePointer<Value>
    public init(_ pointer: UnsafeMutablePointer<Value>) {
        self.pointer = pointer
    }
}

extension PointerBox where Value: ~Copyable {
    public var value: Value {
        unsafeAddress { UnsafePointer(pointer) }
        unsafeMutableAddress { pointer }
    }
}

public struct ReadOnlyBox<Value: ~Copyable>: ~Copyable {
    public let pointer: UnsafePointer<Value>
    public init(_ pointer: UnsafePointer<Value>) {
        self.pointer = pointer
    }
}

extension ReadOnlyBox where Value: ~Copyable {
    public var value: Value {
        unsafeAddress { pointer }
    }
}

public struct ConcreteBox: ~Copyable {
    public let pointer: UnsafeMutablePointer<TrackedValue>
    public init(_ pointer: UnsafeMutablePointer<TrackedValue>) {
        self.pointer = pointer
    }
    public var value: TrackedValue {
        unsafeAddress { UnsafePointer(pointer) }
        unsafeMutableAddress { pointer }
    }
}

@inline(never)
public func readGeneric(_ box: borrowing PointerBox<TrackedValue>) -> Int {
    box.value.number
}

@inline(never)
public func readOnlyGeneric(_ box: borrowing ReadOnlyBox<TrackedValue>) -> Int {
    box.value.number
}

@inline(never)
public func readConcrete(_ box: borrowing ConcreteBox) -> Int {
    box.value.number
}

public func runAddressorBorrow() -> String {
    trackedDeinitCount = 0
    let ptr = UnsafeMutablePointer<TrackedValue>.allocate(capacity: 1)
    ptr.initialize(to: TrackedValue(42))
    let g = PointerBox(ptr)
    let ro = ReadOnlyBox(UnsafePointer(ptr))
    let c = ConcreteBox(ptr)
    let values = [
        readGeneric(g),
        g.value.number,
        readOnlyGeneric(ro),
        ro.value.number,
        readConcrete(c),
        c.value.number,
    ]
    let before = trackedDeinitCount
    ptr.deinitialize(count: 1)
    let after = trackedDeinitCount
    ptr.deallocate()
    return "\(values)|\(before)|\(after)"
}
