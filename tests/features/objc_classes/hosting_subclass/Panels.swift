import SwiftUI

struct Label: View {
    let text: String
    var body: some View { Text(text) }
}

/// The superclass is generic, comes from a library that may change, and has Objective-C classes above it.
class Panel: NSHostingController<Label> {
    var name = "panel"
    var opened = 0
    @objc dynamic var level: Int = 3

    @objc func open(_ sender: Any?) {
        opened += 1
        print("open", name, opened, sender is String)
    }

}

@objc(NamedPanel) class SidePanel: Panel {
    let side: String

    init(side: String) {
        self.side = side
        super.init(rootView: Label(text: side))
        name = "side " + side
    }

    @objc required dynamic init?(coder: NSCoder) { nil }

    override func open(_ sender: Any?) {
        print("from the \(side)")
        super.open(sender)
    }
}

extension SidePanel {
    @objc func fold() -> Int { opened * 10 }
    @objc(foldTo:) func fold(to n: Int) -> String { "\(name) \(n)" }
}
