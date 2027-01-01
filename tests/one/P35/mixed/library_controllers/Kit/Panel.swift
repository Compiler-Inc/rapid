import AppKit

open class Panel: NSView {
    public var count = 0 { didSet { changed(from: oldValue) } }
    var log: [Int] = []

    public override init(frame: NSRect) {
        super.init(frame: frame)
        setUp()
    }

    public required init?(coder: NSCoder) { super.init(coder: coder) }

    open func setUp() { log.append(1) }
    @objc open func tapped(_ sender: Any?) { count += 1 }
    private func changed(from old: Int) { log.append(old) }
    public func history() -> [Int] { log }
}
