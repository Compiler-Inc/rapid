import AppKit

final class Dial: NSView {
    let name: String
    init(_ name: String, turned: () -> Void) {
        self.name = name
        super.init(frame: .zero)
        turned()
    }
    required init?(coder: NSCoder) { nil }
}

final class DialController: NSViewController {
    override func loadView() { view = Dial("in a controller") {} }
}

#Preview("One") {
    Dial(firstName) {}
}

#Preview("Controller") {
    DialController()
}

// What a preview uses may stand behind it.
private let firstName = String("first")
