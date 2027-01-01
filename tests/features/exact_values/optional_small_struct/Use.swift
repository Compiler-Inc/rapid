func size(_ n: Double) -> Size? {
    if n < 0 { return nil }
    return Size(width: n, height: n * 2)
}

func dot(_ n: Int) -> Dot? {
    if n < 0 { return nil }
    return Dot(x: 5, y: -5)
}

func height(_ s: Size?) -> Double {
    guard let s = s else { return -1 }
    return s.height
}
