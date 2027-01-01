import Foundation
import CoreGraphics

func weakGone(_ m: Model) { do { let f = Model(); m.friend = f }; note(m.friend == nil) }
