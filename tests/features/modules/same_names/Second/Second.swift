public func hello() -> String { "hello from Second" }
public func measure(_ n: Int, by factor: Int = 3) -> Int { n * factor }
public func wrap<T>(_ value: T) -> [T] { [value, value] }
public let version = "Second 1.0"
nonisolated(unsafe) public var counter = 20
public struct Label {
    public let text: String
    public init(_ text: String) { self.text = "Second: \(text)" }
}
