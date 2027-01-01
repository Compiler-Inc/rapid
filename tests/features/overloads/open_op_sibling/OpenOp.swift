import CoreGraphics
import simd

extension CGFloat {
    static let step: CGFloat = 44
}

func pickLower<T: Comparable>(_ a: T, _ b: T) -> T {
    min(a, b)
}

func offsetNested(for height: CGFloat) -> CGFloat {
    min(.zero, (height - .step) / 2).rounded()
}

func openBinaryFirst(for height: CGFloat) -> CGFloat {
    pickLower((.zero - .step) / 2, height)
}

func openPrefixFirst(for height: CGFloat) -> CGFloat {
    pickLower(-.step, height)
}
