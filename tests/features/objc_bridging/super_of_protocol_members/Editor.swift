import AppKit
class Editor: NSTextView {
    var log: [String] = []
    override func windowLevel() -> Int { return super.windowLevel() + 5 }
    override var documentVisibleRect: NSRect { var r = super.documentVisibleRect; r.size.width += 1; return r }
    func inside() -> Int { windowLevel() + super.windowLevel() + self.windowLevel() + Int(documentVisibleRect.width) }
    func lazyOne() -> () -> Int { { self.windowLevel() + super.windowLevel() } }
    lazy var level = windowLevel
}
final class Deep: Editor, NSTextFieldDelegate { override func windowLevel() -> Int { super.windowLevel() * 2 } }
