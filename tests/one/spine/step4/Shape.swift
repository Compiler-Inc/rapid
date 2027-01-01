enum Shape {
    case none
    case square(Int)
    case box(Int, Int)
}

func area(_ s: Shape) -> Int {
    switch s {
    case .none: return 0
    case .square(let side): return side * side
    case .box(let w, let h): return w * h
    }
}

func shape(_ w: Int, _ h: Int) -> Shape {
    if w == 0 { return .none }
    if w == h { return .square(w) }
    return .box(w, h)
}
