import AppKit

protocol Themed { func theme() -> String }
extension Themed { func twice() -> String { theme() + theme() } }
struct Dark: Themed { func theme() -> String { "dark " } }

final class Form: NSView {
    @IBOutlet private var fields: [NSTextField]!
    var owner: (any Themed)!
    var limits: Set<Int>!

    func load(_ names: [String]) {
        fields = names.map { NSTextField(labelWithString: $0) }
        limits = [3, 1, 2]
    }

    @IBAction func disable(_ sender: Any?) { fields.forEach { $0.isEnabled = false } }

    func states() -> [Bool] {
        var all: [Bool] = []
        for field in fields { all.append(field.isEnabled) }
        return all
    }

    func texts() -> String { fields.reduce("") { $0 + $1.stringValue + "," } }
    func first() -> String { fields.first?.stringValue ?? "none" }
    func says() -> String { owner.theme() + owner.twice() }
    func sum() -> Int { limits.reduce(0, +) + limits.count }
    func isEmpty() -> Bool { fields == nil }
}
