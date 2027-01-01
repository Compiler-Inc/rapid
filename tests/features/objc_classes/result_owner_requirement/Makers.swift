import Foundation
public final class Item: NSObject {
    public let n: Int
    public init(_ n: Int) { self.n = n }
    deinit { print("gone", n) }
}
@objc public protocol Maker {
    @objc(newThing) func thing() -> Item
    @objc(copyItem) var item: Item { get }
    @objc(plain) func newPlain() -> Item
}
public final class Shop: NSObject, Maker {
    public func thing() -> Item { Item(1) }
    public var item: Item { Item(2) }
    public func newPlain() -> Item { Item(3) }
}
public func ask(_ m: any Maker) { print(m.thing().n, m.item.n, m.newPlain().n) }
