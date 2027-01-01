import UIKit

final class TitleLabel: UILabel {
    var insets = UIEdgeInsets(top: 1, left: 2, bottom: 3, right: 4)

    override func textRect(forBounds bounds: CGRect, limitedToNumberOfLines lines: Int) -> CGRect {
        super.textRect(forBounds: bounds.inset(by: insets), limitedToNumberOfLines: lines)
    }

    override var text: String? { didSet { say("text \(oldValue ?? "none") \(text ?? "none")") } }
}

final class PadField: UITextField {
    override func textRect(forBounds bounds: CGRect) -> CGRect { bounds.insetBy(dx: 5, dy: 0) }
    override func editingRect(forBounds bounds: CGRect) -> CGRect { textRect(forBounds: bounds) }
}

final class RoundButton: UIButton {
    override var isHighlighted: Bool { didSet { alpha = isHighlighted ? 0.5 : 1 } }

    override init(frame: CGRect) {
        super.init(frame: frame)
        layer.cornerRadius = 6
        setTitle("go", for: .normal)
    }

    required init?(coder: NSCoder) { fatalError("no archive") }
}
