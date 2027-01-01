import QuartzCore
import Foundation
import CoreGraphics

func options(_ v: CALayer) { v.maskedCorners = .layerMinXMinYCorner; show(v.maskedCorners == .layerMinXMinYCorner) }
