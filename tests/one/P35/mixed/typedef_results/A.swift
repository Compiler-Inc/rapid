import AppKit

final class Card: NSView {
    var curve: CALayerCornerCurve = .continuous
    func round(_ layer: CALayer) {
        layer.cornerCurve = curve
        curve = layer.cornerCurve == .circular ? .continuous : .circular
        layer.cornerCurve = curve
    }
    @discardableResult func fill(_ views: [NSView]) -> Int {
        views.forEach(addSubview)
        return subviews.count
    }
}

func name(of error: NSException) -> String { error.name.rawValue }
func known(_ error: NSException) -> Bool { error.name == .rangeException }

@MainActor func swap(_ a: CALayer, _ b: CALayer) -> [CALayerContentsGravity] {
    let old = a.contentsGravity
    a.contentsGravity = b.contentsGravity
    b.contentsGravity = old
    return [a.contentsGravity, b.contentsGravity]
}

@MainActor func colors(_ space: NSColorSpace, _ color: NSColor) -> String? {
    let appearance: NSAppearance? = NSAppearance(named: .darkAqua)
    return appearance?.bestMatch(from: [.aqua, .darkAqua])?.rawValue
}

@MainActor func run() {
    let layer = CALayer(), other = CALayer()
    let card = Card(frame: .zero)
    card.round(layer)
    print(layer.cornerCurve.rawValue, card.curve.rawValue)
    other.contentsGravity = .center
    for i in 1...3 { print(i, swap(layer, other).map { $0.rawValue }) }
    let error = NSException(name: .rangeException, reason: "far", userInfo: nil)
    print(name(of: error), known(error), known(NSException(name: .genericException, reason: nil)))
    print(card.fill([NSView(), Card()]), card.fill([NSView()]))
    print(colors(.sRGB, .red) ?? "none")
    let stack = NSStackView()
    [NSView(), NSView()].forEach(stack.addArrangedSubview)
    print(stack.arrangedSubviews.count)
    let mode = RunLoop.main.currentMode
    print(mode?.rawValue ?? "no mode")
}
