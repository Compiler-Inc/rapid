import Foundation
import CoreGraphics

func closure(_ m: Model) { let f = { m.count += 1 }; f(); note(m.count) }
