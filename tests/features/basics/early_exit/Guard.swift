func root(_ n: Int) -> Int {
    guard n >= 0 else {
        return -1
    }
    var r = 0
    while (r + 1) * (r + 1) <= n {
        r += 1
    }
    return r
}

func unwrap(_ n: Int?) -> Int {
    guard let n else { return -5 }
    return n + 1
}
