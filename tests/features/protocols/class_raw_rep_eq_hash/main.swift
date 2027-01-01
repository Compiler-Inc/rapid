final class Token: Coded, Equatable, Hashable {
    let rawValue: Int
    init?(rawValue: Int) { self.rawValue = rawValue }
}

let a = Token(rawValue: 5)!
let b = Token(rawValue: 5)!
let c = Token(rawValue: 6)!
print(a == b, a == c, a.hashValue == b.hashValue)
