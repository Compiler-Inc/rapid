// A cast to each type of a pack, which may be an Optional itself.
func pack<each T>(_ x: Int?, _: repeat (each T).Type) -> [Bool] {
    var out: [Bool] = []
    repeat out.append(x is each T)
    return out
}
