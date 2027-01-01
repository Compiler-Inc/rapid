func halvings(_ start: Int) -> Int {
    var n = start
    var steps = 0
    while n > 1 {
        n /= 2
        steps += 1
    }
    return steps
}
