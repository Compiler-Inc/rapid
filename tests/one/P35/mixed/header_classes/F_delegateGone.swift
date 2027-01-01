import QuartzCore
import Foundation
import CoreGraphics

func delegateGone(_ v: CALayer) { do { let w = Watcher(); v.delegate = w }; show(v.delegate == nil) }
