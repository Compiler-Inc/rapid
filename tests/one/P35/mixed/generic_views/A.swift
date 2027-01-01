import AppKit
class Cell<V: NSView>: NSView {
    let inner: V
    init(inner: V) { self.inner = inner; super.init(frame: .zero); addSubview(inner) }
    @available(*, unavailable) required init?(coder: NSCoder) { fatalError() }
    func resize(_ v: V) -> Int { subviews.count }
}
final class ButtonCell: Cell<NSButton> {
    override func resize(_ v: NSButton) -> Int { super.resize(v) + 10 }
}
@MainActor func go() {
    let b = NSButton()
    let c = ButtonCell(inner: b)
    print(c.resize(b), (c as Cell<NSButton>).resize(b), c.subviews.first === b)
}
@MainActor func run() { go() }
