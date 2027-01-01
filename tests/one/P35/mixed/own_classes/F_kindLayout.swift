import Foundation
import CoreGraphics
struct KindPair { var kind: Kind; var other: UInt8 }
func kindLayout(_ k: Kind) { let p = KindPair(kind: k, other: 9); note(kindOf(p) == .high); note(Int(p.other)); note(MemoryLayout<KindPair>.size) }
