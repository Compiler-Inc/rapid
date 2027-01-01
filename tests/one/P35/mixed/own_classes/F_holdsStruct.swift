import Foundation
import CoreGraphics

func holdsStruct(_ b: inout Pair) { b.model.count += 1; b.model.text = "in"; note(b.model.text) }
