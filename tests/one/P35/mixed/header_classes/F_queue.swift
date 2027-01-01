import QuartzCore
import Foundation
import CoreGraphics

func queue() { let q = OperationQueue(); q.name = "queue"; q.maxConcurrentOperationCount = 1; show(q.name); show(q.maxConcurrentOperationCount) }
