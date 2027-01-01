import QuartzCore
import Foundation
import CoreGraphics

func operation(_ o: BlockOperation) { o.completionBlock = { show("done") }; show(o.completionBlock != nil); show(o.isReady) }
