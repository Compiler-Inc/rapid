public struct Tri<A, B, C, D> { public var a: A, b: B, c: C, d: D; public init(_ a: A, _ b: B, _ c: C, _ d: D) { self.a = a; self.b = b; self.c = c; self.d = d } }
extension Tri: Equatable where A == B, B == C, C == D, A: Equatable {}
