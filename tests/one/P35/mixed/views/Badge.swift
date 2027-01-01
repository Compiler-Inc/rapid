import UIKit

class Badge: UIView {
    var count = 0 { didSet { say("count \(oldValue) \(count)") } }
    let inset: CGFloat = 4
    private let label = UILabel()
    lazy var mark: UIView = {
        let made = UIView()
        made.tag = 7
        self.addSubview(made)
        return made
    }()

    override init(frame: CGRect) {
        super.init(frame: frame)
        addSubview(label)
        label.text = "new"
    }

    required init?(coder: NSCoder) { super.init(coder: coder) }

    override func layoutSubviews() {
        super.layoutSubviews()
        label.frame = bounds.insetBy(dx: inset, dy: inset)
        say("layout \(label.frame.width) \(label.text ?? "none")")
    }

    override var intrinsicContentSize: CGSize { CGSize(width: 40, height: 20) }
    override func sizeThatFits(_ size: CGSize) -> CGSize { CGSize(width: size.width / 2, height: 10) }
    override var isHidden: Bool { didSet { say("hidden \(oldValue) \(isHidden)") } }

    deinit { say("badge gone") }
}
