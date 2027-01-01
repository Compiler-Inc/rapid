func realCalc<T: RealLike>(_ a: T, _ b: T, _ xs: [T]) -> T {
    let divFn: (T, T) -> T = (/)
    let addFn: (T, T) -> T = (+)
    let q = a / b
    let inv = 1 / q
    let mapped = xs.map { $0 / 2 }.reduce(0, +)
    var acc = divFn(a, b) + addFn(inv, mapped)
    acc /= 2
    return -acc
}

func refinedCalc<T: RefinedFloat>(_ a: T, _ b: T) -> T {
    -(a + b) / b
}

func pairCalc<T: RealLike>(_ p: Pair<T>, _ q: Pair<T>, _ s: T) -> Pair<T> {
    var r = (p + q) / q
    r += -p
    r /= Pair(s, s)
    return r / s
}

func subProtoDiv<T: SubOp>(_ a: T, _ b: T) -> T { a / b }
func extSubDiv<T: ExtSub>(_ a: T, _ b: T) -> T { a / b }
func extConstrainedAdd<T: ExtBase & ExtTag>(_ a: T, _ b: T) -> T { a + b }
