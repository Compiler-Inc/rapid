public struct Box<T> { public var item: T; var log: [String] = []; public init(_ t: T) { item = t }
  public func map<U>(_ f: (T) throws -> U) rethrows -> Box<U> { Box<U>(try f(item)) } }
extension Box: Equatable where T: Equatable { public static func == (a: Box, b: Box) -> Bool { a.item == b.item } }
public func some() -> some Collection<Int> { [1, 2, 3] }
