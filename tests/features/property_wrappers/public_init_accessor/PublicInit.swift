public struct PublicInit {
    public var _a: Int
    public var x: Int {
        @storageRestrictions(initializes: _a)
        init(v) { _a = v }
        get { _a }
        set { _a = newValue }
    }
    public init(x: Int) { self.x = x }
}

public struct PublicAccesses {
    public var _a: Int
    public var _b: Int
    public var x: Int {
        @storageRestrictions(initializes: _a, accesses: _b)
        init(v) { _a = v + _b }
        get { _a }
        set { _a = newValue }
    }
    public init(b: Int, x: Int) {
        self._b = b
        self.x = x
    }
}

public struct PublicPrivateBacking {
    private var _a: Int
    public var x: Int {
        @storageRestrictions(initializes: _a)
        init(v) { _a = v * 2 }
        get { _a }
        set { _a = newValue }
    }
    public init(x: Int) { self.x = x }
}

public struct UsableFromInlineInit {
    public var _a: Int
    @usableFromInline var x: Int {
        @storageRestrictions(initializes: _a)
        init(v) { _a = v + 1 }
        get { _a }
        set { _a = newValue }
    }
    public init(x: Int) { self.x = x }
}

public struct InlinableInit {
    public var _a: Int
    public var x: Int {
        @storageRestrictions(initializes: _a)
        @inlinable init(v) { _a = v + 2 }
        get { _a }
        set { _a = newValue }
    }
    @inlinable public init(x: Int) { self.x = x }
}

@propertyWrapper
public struct PublicBox<T> {
    public var wrappedValue: T
    public init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}

public struct WrappedOwner {
    @PublicBox public var value: Int = 9
    public init() {}
}
