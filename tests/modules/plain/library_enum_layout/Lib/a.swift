public import SwiftUI
public struct Outline { public var before: Int8; public var path: Path; public var after: Int8
  public init(_ path: Path) { before = 7; self.path = path; after = 9 } }
public func box(_ w: Double) -> Path { Path(CGRect(x: 1, y: 2, width: w, height: 4)) }
public func bounds(_ p: Path) -> CGRect { p.boundingRect }
public func swapped(_ o: Outline, _ p: inout Path) -> Outline { var n = o; n.path = p; p = o.path; return n }
