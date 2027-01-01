import Foundation
import CoreGraphics

func twice(_ m: Model) { m.next = m; m.next!.next!.frame.size.width *= 2; note(m.frame) }
