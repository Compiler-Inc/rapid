import UIKit
class L: UILabel { var note: String? }
class M: L {}
class V: UIView {
  let label: UILabel = UILabel()
  override init(frame: CGRect) { super.init(frame: frame) }
  required init?(coder: NSCoder) { fatalError("no") }
  override func layoutSubviews() { super.layoutSubviews() }
}
class LeftOut: UILabel { let k: Int; init(k: Int) { self.k = k; super.init(frame: .zero) }; required init?(coder: NSCoder) { fatalError("no") } }
