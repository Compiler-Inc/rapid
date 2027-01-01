import Foundation
import CoreGraphics

func block(_ m: Model) { m.made = { $0 * 2 }; note(m.made?(21)); m.made = nil; note(m.made == nil) }
