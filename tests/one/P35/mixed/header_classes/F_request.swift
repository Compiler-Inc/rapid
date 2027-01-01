import QuartzCore
import Foundation
import CoreGraphics

func request(_ r: NSMutableURLRequest) { r.httpMethod = "PUT"; r.timeoutInterval /= 2; show(r.httpMethod); show(r.timeoutInterval) }
