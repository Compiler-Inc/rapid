import QuartzCore
import Foundation
import CoreGraphics

func optionsInsert(_ v: CALayer) { v.maskedCorners.insert(.layerMaxXMinYCorner); show(v.maskedCorners == .layerMinXMinYCorner) }
