@available(macOS 12, iOS 14, *) @_originallyDefinedIn(module: "OldLib", iOS 15, macOS 13) public struct Moved { public var a = 3; public init() {}; public func f() -> Int { a }; public struct In { public init() {}; public func g() -> Int { 1 } } }
@available(macOS 12, iOS 14, *) @_originallyDefinedIn(module: "iOSLib", iOS 15) public func notHere() -> Int { 9 }
extension Moved { public func ext() -> Int { 4 } }
@available(macOS 12, iOS 14, *) @_originallyDefinedIn(module: "OldLib", iOS 15, macOS 13) open class K { public init() {}; open func k() -> Int { 7 } }
