import QuartzCore
import Foundation
import CoreGraphics

func transform(_ v: CALayer) { v.transform.m11 = 2; show(v.transform.m11) }
