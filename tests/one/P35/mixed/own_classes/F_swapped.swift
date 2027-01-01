import Foundation
import CoreGraphics

func swapped(_ m: Model, _ f: Model) { swap(&m.count, &f.count); note(m.count); note(f.count) }
