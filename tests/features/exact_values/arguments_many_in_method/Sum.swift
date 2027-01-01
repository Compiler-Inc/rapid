struct Weights {
    var base: Int
    var scale: Int

    func sum(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int) -> Int {
        return (a + b + c + d + e + f + g) * scale + base
    }
}
