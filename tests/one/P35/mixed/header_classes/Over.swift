import QuartzCore
import Foundation
class Layer: CALayer {
    override var isHidden: Bool { get { super.isHidden } set { show("hide"); super.isHidden = newValue; super.frame.size.width += 1 } }
    override var name: String? { didSet { show("name"); show(oldValue) } }
    override class func needsDisplay(forKey key: String) -> Bool { key == "name" || super.needsDisplay(forKey: key) }
}
