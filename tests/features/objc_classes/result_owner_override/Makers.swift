import Foundation
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n } }
@objc public protocol Maker { @objc(newThing) func thing() -> Item }
open class Shop: NSObject, Maker { open func thing() -> Item { Item(1) } }
public final class Big: Shop { public override func thing() -> Item { Item(2) } }
public func ask(_ m: any Maker) { print(m.thing().n) }
