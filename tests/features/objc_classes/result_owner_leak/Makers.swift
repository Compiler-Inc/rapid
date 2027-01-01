import Foundation
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n; live += 1 }; deinit { live -= 1 } }
nonisolated(unsafe) public var live = 0
@objc public protocol Maker { @objc(plain) func newItem() -> Item }
public final class Shop: NSObject, Maker { public func newItem() -> Item { Item(1) } }
public func ask(_ m: any Maker) { print(m.newItem().n) }
