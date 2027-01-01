// -gline-tables-only: lines and functions, no variables and no types.
func area<T: BinaryInteger>(_ w: T, _ h: T) -> T { let a = w * h; return a }
func early(_ n: Int) -> String {
    if n > 3 { let big = n * 2; return "big \(big)" }
    let small = n + 1
    return "small \(small)"
}
