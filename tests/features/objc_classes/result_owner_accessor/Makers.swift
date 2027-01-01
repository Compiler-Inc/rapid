import Foundation
nonisolated(unsafe) public var live = 0
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n; super.init(); live += 1 }; deinit { live -= 1 } }
@objc public protocol Maker {
    var a: Item { @objc(newA) get }
    var newB: Item { @objc(plainB) get }
    @objc(newC) var c: Item { get set }
    var newD: Item { get }
}
public final class Shop: NSObject, Maker {
    public var a: Item { Item(1) }
    public var newB: Item { Item(2) }
    public var c: Item { get { Item(3) } set { print("set", newValue.n) } }
    public var newD: Item { Item(4) }
}
public final class Own: NSObject {
    @objc public var a: Item { @objc(copyA) get { Item(5) } }
    @objc public var newB: Item { @objc(plainB) get { Item(6) } }
    @objc(copyC) public dynamic var c: Item { Item(7) }
    @objc public dynamic var newD: Item { Item(8) }
}
public func ask(_ m: any Maker) { autoreleasepool { print(m.a.n, m.newB.n, m.c.n, m.newD.n); m.c = Item(9) }; print("live", live) }
public func own(_ m: Own) { autoreleasepool { print(m.a.n, m.newB.n, m.c.n, m.newD.n) }; print("live", live) }
