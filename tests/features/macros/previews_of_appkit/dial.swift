import AppKit
import SwiftUI

final class Dial: NSView {
    var turns = 0
    init(turns: Int) {
        self.turns = turns
        super.init(frame: .zero)
    }
    required init?(coder: NSCoder) { nil }
}

final class DialController: NSViewController {
    override func loadView() { view = Dial(turns: 3) }
}

#Preview { Dial(turns: 1) }

#Preview("Changed") {
    let dial = Dial(turns: 1)
    dial.turns += 1
    return dial
}

#Preview("Controller") { DialController() }

#Preview("View") { Text("a view") }
