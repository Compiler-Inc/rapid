// Records whose conditions name protocols of Objective-C: they refer to what Objective-C has of these.
import Foundation

@objc public protocol Named { func name() -> String }
@objc public protocol Counted: Named { func count() -> Int }

public protocol Shown: Named { func shown() -> String }
protocol Both: Counted, NSLocking { associatedtype Part: Named; func part() -> Part }

public struct Holder<T: Named> { public var item: T; public init(_ item: T) { self.item = item } }
enum Choice<T: Counted & Sendable> { case one(T), none }
final class Keeper<T: NSLocking & Both> { var kept: T; init(_ kept: T) { self.kept = kept } }

extension Holder: CustomStringConvertible where T: Counted {
    public var description: String { "\(item.name()) x \(item.count())" }
}
extension Shown { public func shown() -> String { "<" + name() + ">" } }

public final class Plain: NSObject, Shown { public func name() -> String { "plain" } }
final class Full: NSObject, Both, @unchecked Sendable {
    func name() -> String { "full" }
    func count() -> Int { 3 }
    func lock() {}
    func unlock() {}
    func part() -> Plain { Plain() }
}

func describe<T: Named>(_ item: T) -> Any { Holder(item) }
func parts<T: Both>(_ item: T) -> Any { (Keeper(item), item.part().name(), Holder(item.part())) }
