@propertyWrapper public struct Logged<T> {
    public var wrappedValue: T
    public var projectedValue: Logged<T> { self }
    public init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}

@MainActor public final class Holder {
    @Logged nonisolated(unsafe) public var value: Int = 1
    public init() {}
    public nonisolated func updateAndRead(_ next: Int) -> Int {
        value = next
        return value
    }
}

@MainActor public struct Boxed {
    @Logged nonisolated(unsafe) public var count: Int = 3
    public init() {}
    public nonisolated func read() -> Int { count }
}

public struct Observed {
    public var log: [String] = []
    @Logged public var plain: Int = 1 {
        willSet { log.append("will:\(#function):\(newValue)") }
        didSet { log.append("did:\(#function):\(oldValue)") }
    }
    @Logged public var returning: Int = 1 {
        willSet {
            let fromClosure = { #function }
            func helper(_ caller: String = #function) -> String { "\(#function)/\(caller)" }
            log.append("rwill:\(#function):\(fromClosure()):\(helper())")
            if newValue < 0 { return }
            var nested: Int = 0 {
                didSet { log.append("nested:\(#function)") }
            }
            nested = 1
        }
        didSet {
            if oldValue < 0 { return }
            log.append("rdid:\(#function):\({ #function }())")
        }
    }
    public init() {}
}
