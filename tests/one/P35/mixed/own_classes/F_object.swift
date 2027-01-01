import Foundation
import CoreGraphics

func object(_ m: Model) { m.next = m; m.next!.count += 1; note(m.count); m.next = nil; note(m.next == nil) }
