import AppKit

final class Panel: NSWindow {
    var shown = false

    init(size: NSSize) {
        super.init(contentRect: NSRect(origin: .zero, size: size), styleMask: [.titled, .closable], backing: .buffered, defer: true)
        title = "panel"
        isReleasedWhenClosed = false
    }

    override var canBecomeKey: Bool { true }

    override func close() {
        shown = false
        super.close()
        say("closed")
    }
}
