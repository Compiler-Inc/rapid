import Foundation
import CoreGraphics
func kindOf(_ p: KindPair) -> Kind { p.kind }
func makePair(_ k: Kind) -> KindPair { KindPair(kind: k, other: 3) }
