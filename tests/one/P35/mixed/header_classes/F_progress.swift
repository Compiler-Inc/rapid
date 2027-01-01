import QuartzCore
import Foundation
import CoreGraphics

func progress() { let p = Progress(totalUnitCount: 10); p.completedUnitCount += 3; show(p.fractionCompleted) }
