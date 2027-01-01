public func hello() -> String { "hello from First" }
public func measure(_ n: Int, by factor: Int = 2) -> Int { n * factor }
public func wrap<T>(_ value: T) -> [T] { [value] }
public let version = "First 1.0"
nonisolated(unsafe) public var counter = 10
public struct Label {
    public let text: String
    public init(_ text: String) { self.text = "First: \(text)" }
}
