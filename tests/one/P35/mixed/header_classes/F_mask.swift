import QuartzCore
import Foundation
import CoreGraphics

func mask(_ v: CALayer, _ s: CALayer) { v.mask = s; show(v.mask === s) }
