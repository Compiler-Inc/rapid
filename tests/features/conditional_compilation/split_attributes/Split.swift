// Attributes in a branch of their own belong to the declaration behind the `#endif`.
#if compiler(>=6.0)
@frozen
#endif
public struct Box {
    var value: Int

    #if hasAttribute(discardableResult)
    @discardableResult
    #endif
    mutating func add(_ n: Int) -> Int {
        value += n
        return value
    }
}

@discardableResult
#if hasAttribute(inlinable)
@inlinable
#endif
#if compiler(<5.0)
@available(*, unavailable)
#endif
public func plain(_ x: Int) -> Int { x + 1 }

#if hasAttribute(nonexhaustive)
@nonexhaustive
#endif
public enum Kind {
    case first, second
}

#if NOT_DEFINED
@MainActor
#endif
func free() -> String {
    var box = Box(value: 2)
    box.add(3)
    let kind = Kind.second
    switch kind {
    case .first: return "first"
    case .second: return "\(plain(box.value)) \(kind)"
    }
}
