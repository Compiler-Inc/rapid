import UIKit

@MainActor func useRows() {
    let row = Row(style: .default, reuseIdentifier: "row")
    row.title.text = "x"
    row.prepareForReuse()
    say("\(row.used) \(row.title.text ?? "none") \(row.reuseIdentifier ?? "none")")
    let column = Column([UIView(), UILabel()])
    say("\(column.spacing) \(column.axis == .vertical)")
}
