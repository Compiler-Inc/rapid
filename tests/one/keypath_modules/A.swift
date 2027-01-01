import Foundation

public final class Marks { public var airport = 1; public let code = "BRU"; public init() {} }
open class Open { public final var small: Int8 = 1; public var wide = 2; public let fixed = 3; public init() {} }
public final class Below: Open { public final let ratio = 4.5 }
public final class Generic<T> { public var count = 5; public let value: T; public private(set) var seen = 6; public init(_ value: T) { self.value = value } }
public final class Object: NSObject { public final var number = 7; public final let name = "seven" }
open class Parent: NSObject { public final var kept = [8] }
public struct Pair { public var first = Marks(), second = 9; public init() {} }
open class Worker { public let id = 10; public init() {} }
