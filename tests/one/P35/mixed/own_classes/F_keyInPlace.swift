import Foundation
import CoreGraphics

func keyInPlace(_ m: Model) { m["ab"] += 1; note(m.count) }
