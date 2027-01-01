import QuartzCore
import Foundation
import CoreGraphics

func delegate(_ v: CALayer, _ w: Watcher) { v.delegate = w; show(v.delegate === w) }
