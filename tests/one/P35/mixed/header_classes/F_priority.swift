import QuartzCore
import Foundation
import CoreGraphics

func priority(_ o: BlockOperation) { o.queuePriority = .high; show(o.queuePriority == .high) }
