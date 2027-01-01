import QuartzCore
import Foundation
import CoreGraphics

func gravity(_ v: CALayer) { v.contentsGravity = .center; show(v.contentsGravity == .center) }
