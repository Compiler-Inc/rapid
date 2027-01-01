import QuartzCore
import Foundation
import CoreGraphics

func dictNil(_ d: NSMutableDictionary) { d["a"] = nil; show(d.count) }
