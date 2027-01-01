import Foundation
import CoreGraphics

func maybeObject(_ m: Maybe) { if let l = m.link { note(l == nil) } else { note("no link") } }
