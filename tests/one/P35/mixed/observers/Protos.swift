import Foundation
@objc protocol Named { var title: String? { get set }; @objc optional var count: Int { get }; init(title: String?) }
class HasName: NSObject, Named { var title: String?; let count = 3; required init(title: String?) { self.title = title; super.init() } }
class Below: HasName { var extra = [1, 2]; override var title: String? { willSet { say(newValue ?? "none") } } }
func made<T: Named>(_ t: T.Type) -> T { t.init(title: "made") }
func named(_ n: any Named) -> String { n.title = (n.title ?? "") + "!"; return n.title ?? "?" }
class Falls: NSObject { @objc init?(n: Int) { if n < 0 { return nil } }; @objc init(t: Int) throws { if t < 0 { throw NSError(domain: "d", code: t) } }
    @objc convenience init(both: Int) throws { try self.init(t: both) } }
func fall(_ n: Int) -> Int { (Falls(n: n) == nil ? 0 : 1) + ((try? Falls(t: n)) == nil ? 0 : 2) + ((try? Falls(both: n)) == nil ? 0 : 4) }
class Bye: DynBase { let name: String; var kids: [Bye] = []; weak var up: Bye?; init(name: String) { self.name = name; super.init() }; deinit { print("bye", name) } }
class ByeBye: Bye { let more = "more"; deinit { print("byebye", more) } }
func byes() { let b = Bye(name: "a"), c = ByeBye(name: "b"); b.kids = [c]; c.up = b; autoreleasepool { _ = [b] as NSArray } }
