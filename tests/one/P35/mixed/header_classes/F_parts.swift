import QuartzCore
import Foundation
import CoreGraphics

func parts(_ u: NSURLComponents) { u.host = "x.y"; show(u.host); show(u.string) }
