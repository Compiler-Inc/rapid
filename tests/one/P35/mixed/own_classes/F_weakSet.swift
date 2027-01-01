import Foundation
import CoreGraphics

func weakSet(_ m: Model, _ f: Model) { m.friend = f; note(m.friend === f) }
