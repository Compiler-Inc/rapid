import UIKit

final class Row: UITableViewCell {
    let title = UILabel()
    var used = 0

    override init(style: UITableViewCell.CellStyle, reuseIdentifier: String?) {
        super.init(style: style, reuseIdentifier: reuseIdentifier)
        contentView.addSubview(title)
    }

    required init?(coder: NSCoder) { fatalError("no archive") }

    override func prepareForReuse() {
        super.prepareForReuse()
        title.text = nil
        used += 1
    }
}

final class Column: UIStackView {
    init(_ views: [UIView]) {
        super.init(frame: .zero)
        axis = .vertical
        spacing = 3
        for view in views { addArrangedSubview(view) }
    }

    required init(coder: NSCoder) { fatalError("no archive") }

    override func addArrangedSubview(_ view: UIView) {
        super.addArrangedSubview(view)
        say("added \(arrangedSubviews.count)")
    }
}
