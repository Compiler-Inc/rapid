import Foundation
@objc protocol Deals: AnyObject {
    func must() -> Int
    @objc optional func maybe(_ x: Int) -> String
    @objc optional func nothing()
    @objc optional var title: String { get }
    @objc optional func count(in s: String) -> Int
}
final class All: NSObject, Deals {
    func must() -> Int { 1 }
    func maybe(_ x: Int) -> String { "maybe \(x)" }
    func nothing() { print("nothing") }
    var title: String { "all" }
    func count(in s: String) -> Int { s.count }
}
final class Few: NSObject, Deals { func must() -> Int { 2 } }
final class Owner {
    var deals: Deals?
    func ask() {
        print(deals?.maybe?(3) ?? "no", deals?.title ?? "untitled", deals?.count?(in: "abc") ?? -1)
        deals?.nothing?()
        if let d = deals { print(d.must(), d.maybe?(1) ?? "-", d.title as Any) }
    }
}
func run() {
    let o = Owner(); o.ask()
    let a = All(), f = Few()
    o.deals = a; o.ask(); o.deals = f; o.ask()
}
