import AppKit

@objc protocol Deals {
    func must()
    @objc optional func maybe(_ x: Int)
    @objc(isReady) var ready: Bool { get }
}

class Target: NSObject {
    @objc var name = "a"
    @objc var isOpen: Bool { true }
    var calls = ""
    @objc(renamed:) func other(_ x: Any?) { calls += "other " }
    @objc func tap() { calls += "tap " }
    @objc func tap(_ sender: Any?) { calls += "tap: " }
    @objc func two(_ a: Any?, with b: Any?) { calls += "two " }
    @objc func fails() throws {}
    @objc static func shared() {}
    @objc class var one: Int { 1 }
    @objc init(kind: Int) {}
}

final class Low: Target {
    override func tap() { calls += "low " }
    var deal: Deals?
    let first = #selector(Target.two(_:with:))
    lazy var second: Selector = #selector(two)

    func inside() -> [Selector] {
        let later: () -> Selector = { #selector(self.two(_:with:)) }
        return [#selector(two), later(), #selector(tap as () -> Void), #selector(tap(_:)), #selector(other), #selector(getter: name),
                #selector(setter: name), #selector(getter: self.isOpen), #selector(fails), #selector(deal?.must),
                #selector(super.tap as () -> Void)]
    }

    static func types() -> [Selector] { [#selector(shared), #selector(two), #selector(getter: name), #selector(getter: one)] }
}
