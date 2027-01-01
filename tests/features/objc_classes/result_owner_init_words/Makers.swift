import Foundation
nonisolated(unsafe) public var live = 0
public final class Item: NSObject { public let n: Int; public init(_ n: Int) { self.n = n; super.init(); live += 1 }; deinit { live -= 1 } }
@objc public protocol Maker { func initThing() -> Item; @objc(initOther) func other() -> Item; func initialThing() -> Item }
public final class Shop: NSObject, Maker { public func initThing() -> Item { Item(1) }; public func other() -> Item { Item(2) }; public func initialThing() -> Item { Item(3) } }
public class Dyn: NSObject { @objc public dynamic func initMe() -> Item { Item(4) }; @objc public dynamic func initNothing() { print("nothing") } }
public func ask(_ m: any Maker) { autoreleasepool { print(m.initThing().n, m.other().n, m.initialThing().n) }; print("live", live) }
public func dyn(_ m: Dyn) { autoreleasepool { print(m.initMe().n); m.initNothing() }; print("live", live) }
