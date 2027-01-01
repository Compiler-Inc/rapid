func joined(_ a: Int, _ b: Int, _ c: Int) -> Int {
    return a <+> b <+> c
}

func joinedPlus(_ a: Int, _ b: Int, _ c: Int) -> Int {
    return a <+> b + c <+> a
}

func tower(_ a: Int, _ b: Int, _ c: Int) -> Int {
    return a ** b ** c
}

func polynomial(_ x: Int) -> Int {
    return 3 * x ** 2 - 4 * x + 7
}
