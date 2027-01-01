import QuartzCore
import Foundation
import CoreGraphics

func keyed<T: CALayer>(_ v: T) { v.zPosition = 4; show(v.zPosition) }
