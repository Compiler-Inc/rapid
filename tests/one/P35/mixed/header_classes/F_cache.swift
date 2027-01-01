import QuartzCore
import Foundation
import CoreGraphics

func cache(_ c: NSCache<NSString, NSNumber>) { c.countLimit = 3; c.name += "n"; show(c.countLimit); show(c.name) }
