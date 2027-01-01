import QuartzCore
import Foundation
import CoreGraphics

func hidden(_ v: CALayer) { v.isHidden = !v.isHidden; show(v.isHidden) }
