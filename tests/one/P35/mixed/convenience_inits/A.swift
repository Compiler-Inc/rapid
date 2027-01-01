import AppKit
class Mid: NSView {
    var tag2 = 1
    override init(frame: NSRect) { super.init(frame: frame) }
    required init?(coder: NSCoder) { fatalError("none") }
    @objc convenience init(tag: Int) { self.init(frame: .zero); tag2 = tag }
}
final class Leaf: Mid { let more = "m" }
final class Cell: NSTableCellView {
    let id: String
    init(id: String) { self.id = id; super.init(frame: .zero) }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }
}
@MainActor func go() {
    print(Leaf(tag: 7).tag2, Leaf(tag: 7).more, Leaf().tag2, Mid(tag: 3).tag2, Cell(id: "x").id)
}
@MainActor func run() { go() }
