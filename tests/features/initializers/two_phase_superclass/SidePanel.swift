class SidePanel: Panel {
    var inset = trace("inset", 16)
    let side: String

    init(side: String) {
        print("side begins")
        self.side = side
        super.init(height: trace("height", 900))
        children.append("side done")
        width -= inset
        print("side ends")
    }

    override func configure() {
        super.configure()
        children.append("\(side) \(inset)")
    }
}

final class PinnedPanel: SidePanel {
    let pin: Double

    init(pin: Double) {
        self.pin = pin
        super.init(side: pin > 0 ? "right" : "left")
        width += 1
    }

    override func configure() {
        children.append("pin \(pin)")
        super.configure()
    }
}

func outline(_ panel: Panel) -> String {
    return "\(panel.width) \(panel.height) \(panel.children)"
}
