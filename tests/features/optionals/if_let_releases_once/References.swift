final class Token {
    let id: Int
    var uses = 0
    init(id: Int) { self.id = id }
}

func use(_ token: Token?) {
    if let t = token { t.uses += 1 }
}

func useOrTell(_ token: Token?) {
    if let t = token { t.uses += 10 } else { print("no token") }
}

func usesNow(_ token: Token?) -> Int {
    if let t = token { return t.uses }
    return -1
}

func usesOrZero(_ token: Token?) -> Int {
    if let t = token { return t.uses } else { return 0 }
}

func useTwice(_ first: Token?, _ second: Token?) {
    if let a = first {
        if let b = second { b.uses += a.uses }
        a.uses += 100
    }
}
