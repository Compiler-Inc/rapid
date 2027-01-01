import CoreGraphics

/// Without a context a Double beside a CGFloat makes both a Double.
func free(_ g: CGFloat, _ d: Double) {
    let a = larger(g, d), b = larger(d, g), c = larger(g, 0), e = larger(0, d)
    print(a, b, c, e, type(of: a), type(of: c))
}

/// A result that has to be a Double makes the arguments one, a CGFloat does not change a Double.
func wanted(_ g: CGFloat, _ d: Double) {
    let a: Double = larger(g, 1), b: CGFloat = larger(g, d), c: CGFloat = larger(0, d), e: Double = same(g)
    let f: CGFloat = larger(0, larger(g, d)), h: CGFloat? = larger(g, d), i: Double? = larger(g, 2)
    print(a, b, c, e, f, h as Any, i as Any)
}

/// A type around T says what it is.
func inside(_ list: [CGFloat], _ g: CGFloat?, _ d: Double) {
    let a: Double = first(list), b = either(g, d), c: Double = either(g, 0)
    print(a, b, c, type(of: b))
}

func library(_ g: CGFloat, _ d: Double, _ o: CGFloat?) {
    let a: Double = min(max(g, 0), 1), b: CGFloat = max(d, 2), c = o ?? d, e: Double = abs(g - 9)
    print(a, b, c, e, type(of: c), type(of: max(g, d)))
}
