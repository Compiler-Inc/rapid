import AppKit

final class Plain: NSViewController { var count = 2 }

class Named: NSViewController {
    var text = "none"
    convenience init(text: String) {
        self.init()
        self.text = text
    }
}

final class Lowest: Named { let label = 9 }

final class Bare: NSView { var made = true }

final class Pressed: NSButton { var presses = 0 }
