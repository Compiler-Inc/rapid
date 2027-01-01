import Foundation
import CoreGraphics

func weakChain(_ m: Model, _ f: Model) { m.friend = f; m.friend?.count = 8; note(f.count); note(m.friend?.count) }
