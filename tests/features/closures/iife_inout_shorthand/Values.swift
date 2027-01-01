func runImmediateInout() -> (Int, Int, Int) {
    var a = 1
    _ = { $0 = 2 }(&a)
    var b = 10
    _ = { $0 += 5 }(&b)
    var c = 3
    let out = { x in x *= 4; return x + 1 }(&c)
    return (a + b, c, out)
}
