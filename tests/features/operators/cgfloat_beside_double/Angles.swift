import CoreGraphics

/// CGFloat goes in, Double comes out: the operand is converted, not the result.
func doubled(_ x: CGFloat) -> Double { x * 2 }
func half(_ x: CGFloat) -> Double? { x / 2 }
func opposite(_ x: CGFloat) -> CGFloat { -x }
func oppositeDouble(_ x: CGFloat) -> Double { -x }
func radians(_ degrees: Double) -> CGFloat { degrees * .pi / 180 }
func radians(of degrees: CGFloat) -> Double { degrees * .pi / 180 }

func mix(_ a: CGFloat, _ b: CGFloat, _ t: Double) -> CGFloat { a + (b - a) * t }
func mix(_ a: Double, _ b: Double, at t: CGFloat) -> Double { a + (b - a) * t }

struct Ring {
    static let gap: CGFloat = 4
    var radius: CGFloat
    var turn: Double

    var inner: CGFloat { radius - Self.gap * 2 }
    var length: Double { 2 * .pi * radius }
    var arc: CGFloat { length * turn }
    var inset: CGFloat { opposite(-Self.gap) * 0.31 }
    mutating func grow(by step: Double) {
        radius += step
        radius *= 2
        turn -= Ring.gap / 100
    }
}
