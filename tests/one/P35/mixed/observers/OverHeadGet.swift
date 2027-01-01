import Foundation
import QuartzCore
class OverHeadGet: CALayer { override var isHidden: Bool { get { super.isHidden } set { say(1); super.isHidden = newValue; super.opacity = 0.5 } } }
