public struct Old { public init() {} }
@available(macOS 28.0, *) extension Old { public func late() -> Int { 3 }; public static var s: Int { 4 } }
@available(macOS 28.0, *) public enum G { public struct In { public init() {}; public func f() -> Int { 1 } } }
@available(macOS 28.0, *) public final class C { public init() {}; public var v = 5 }
@available(macOS 28.0, *) public protocol P { func p() -> Int }
@available(macOS 28.0, *) extension Old: P { public func p() -> Int { 6 } }
@available(macOS 28.0, *) public func usep(_ p: any P) -> Int { p.p() }
@available(macOS 28.0, *) public let glob = 8
@available(iOS 99, *) public func ios() -> Int { 9 }
