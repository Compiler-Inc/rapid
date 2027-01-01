import QuartzCore
import Foundation
import CoreGraphics

func sublayers(_ v: CALayer, _ s: CALayer) { v.sublayers = [s]; show(v.sublayers!.count); show(s.superlayer === v) }
