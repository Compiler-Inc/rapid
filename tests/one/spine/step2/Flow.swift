func sum(to n: Int) -> Int {
    var total = 0
    var i = 1
    while i <= n {
        total = total + i
        i += 1
    }
    return total
}

func larger(_ a: Int, _ b: Int) -> Int {
    if a > b {
        return a
    } else {
        return b
    }
}

func sign(_ a: Int) -> Int {
    let result: Int
    if a < 0 { result = -1 } else if a == 0 { result = 0 } else { result = 1 }
    return result
}

func both(_ n: Int) -> Int { return larger(sum(to: n), twice(n)) }
