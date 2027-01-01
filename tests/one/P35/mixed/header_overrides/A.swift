import AppKit
class Pane: NSView {
    override var isFlipped: Bool { true }
    override var intrinsicContentSize: NSSize { NSSize(width: 10, height: 20) }
    override var isHidden: Bool { didSet { print("hidden", oldValue, isHidden) } }
    override var frame: NSRect { get { super.frame } set { print("set", newValue.width); super.frame = newValue } }
    override class var isCompatibleWithResponsiveScrolling: Bool { false }
    override func hitTest(_ p: NSPoint) -> NSView? { super.hitTest(p) }
    override func layout() { super.layout(); print("layout") }
    override func updateLayer() {}
}
@MainActor func go() {
    let p = Pane(frame: NSRect(x: 0, y: 0, width: 5, height: 5))
    p.isHidden = true
    p.frame = NSRect(x: 1, y: 1, width: 9, height: 9)
    let v: NSView = p
    print(v.isFlipped, v.intrinsicContentSize.height, v.frame.width, type(of: v).isCompatibleWithResponsiveScrolling)
    p.layout()
}
@MainActor func run() { go() }
