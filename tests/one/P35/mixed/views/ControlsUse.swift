import UIKit

@MainActor func useControls() {
    let label = TitleLabel()
    label.text = "a"
    label.text = nil
    say("\(label.insets.left)")
    let field = PadField(frame: CGRect(x: 0, y: 0, width: 100, height: 20))
    say("\(field.editingRect(forBounds: field.bounds).width)")
    let button = RoundButton(frame: .zero)
    button.isHighlighted = true
    say("\(button.alpha) \(button.layer.cornerRadius) \(button.title(for: .normal) ?? "none")")
    button.isHighlighted = false
    say("\(button.alpha)")
}
