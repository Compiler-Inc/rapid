import Foundation
nonisolated(unsafe) public var live = 0
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n; super.init(); live += 1 }; deinit { live -= 1 } }
@objc public protocol Root { @objc(newRoot) func root() -> Item; @objc(copyOpt) optional func opt() -> Item; @objc(newClass) static func made() -> Item }
@objc public protocol Leaf: Root { @objc(plainLeaf) func copyLeaf() -> Item }
open class Shop: NSObject, Leaf {
    open func root() -> Item { Item(1) }
    open func opt() -> Item { Item(2) }
    open class func made() -> Item { Item(3) }
    open func copyLeaf() -> Item { Item(4) }
}
open class Further: Shop { open override func root() -> Item { Item(11) }; open override class func made() -> Item { Item(13) }; open override func copyLeaf() -> Item { super.copyLeaf() } }
public final class Last: Further { public override func root() -> Item { super.root() }; public override func opt() -> Item { Item(22) } }
public func ask(_ m: any Leaf) { autoreleasepool { print(m.root().n, type(of: m).made().n, m.copyLeaf().n) }; print("live", live) }
