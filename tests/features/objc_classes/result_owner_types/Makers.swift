import Foundation
nonisolated(unsafe) public var live = 0
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n; super.init(); live += 1 }; deinit { live -= 1 } }
@objc public protocol Maker {
    @objc(newText) func text() -> String
    @objc(copyList) func list() -> [Item]
    @objc(mutableCopyMaybe:) func maybe(_ yes: Bool) -> Item?
    @objc(allocThrow:error:) func throwing(_ n: Int) throws -> Item
    @objc(newest) func newish() -> Item
    @objc(_newHidden) func hidden() -> Item
    @objc(newBlock) func block() -> () -> Item
}
extension Item: Error {}
public class Shop: NSObject {}
extension Shop: Maker {
    public func text() -> String { "a text that lies on the heap \(live)" }
    public func list() -> [Item] { [Item(1), Item(2)] }
    public func maybe(_ yes: Bool) -> Item? { yes ? Item(3) : nil }
    public func throwing(_ n: Int) throws -> Item { if n == 0 { throw NSError(domain: "d", code: 3) }; return Item(4) }
    public func newish() -> Item { Item(5) }
    public func hidden() -> Item { Item(6) }
    public func block() -> () -> Item { let i = Item(7); return { i } }
}
public func ask(_ m: any Maker) { autoreleasepool { print(m.text(), m.list().count, m.maybe(true)?.n as Any, m.maybe(false) as Any, (try? m.throwing(0)) as Any, (try? m.throwing(1))?.n as Any, m.newish().n, m.hidden().n, m.block()().n) }; print("live", live) }
