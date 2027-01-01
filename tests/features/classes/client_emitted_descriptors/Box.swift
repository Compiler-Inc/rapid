public class ClientBox<Value> {
    @usableFromInline
    internal var _value: Value

    @_alwaysEmitIntoClient
    public init(_ value: Value) {
        self._value = value
    }

    @_alwaysEmitIntoClient
    internal var _current: Value {
        _value
    }

    @_alwaysEmitIntoClient
    public func read() -> Value {
        _current
    }

    internal var label: String {
        "\(_current)"
    }
}

internal class InternalBox<Value> {
    public var stored: Value

    public init(_ value: Value) {
        self.stored = value
    }

    internal var peek: Value {
        stored
    }

    public func read() -> Value {
        peek
    }
}
