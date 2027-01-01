import AppKit

class Pane: NSView {
    var color = NSColor.red { didSet { needsDisplay = true } }
    lazy var label = NSTextField(labelWithString: "pane")
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    override init(frame: NSRect) {
        super.init(frame: frame)
        addSubview(label)
    }

    required init?(coder: NSCoder) { super.init(coder: coder) }

    override func layout() {
        super.layout()
        say("layout \(subviews.count)")
    }

    override func viewDidMoveToSuperview() {
        super.viewDidMoveToSuperview()
        say("moved \(superview != nil)")
    }

    deinit { say("pane gone") }
}
