import Foundation
import CoreGraphics

func inoutArg(_ m: Model) { bump(&m.count); note(m.count) }
