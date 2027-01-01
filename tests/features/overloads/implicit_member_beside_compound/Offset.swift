import CoreGraphics
import simd

extension CGFloat {
    static let step: CGFloat = 44
}

func offset(for height: CGFloat, drop: CGFloat) -> CGFloat {
    min(.zero, (height - .step) / 2).rounded() + drop
}

func pickLower<T: Comparable>(_ a: T, _ b: T) -> T {
    min(a, b)
}

func constrainedOrder(for height: CGFloat) -> CGFloat {
    pickLower(.zero, height - .step)
}
