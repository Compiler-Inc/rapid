import QuartzCore
import Foundation
import CoreGraphics

func threadStore() { let t = Thread.current; t.threadDictionary["k"] = 5; showAny(t.threadDictionary["k"]) }
