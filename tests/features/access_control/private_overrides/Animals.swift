class Animal {
    fileprivate func secret() -> Int { 1 }
    fileprivate var hint: String { "animal" }
    func reveal() -> String { "\(hint) \(secret())" }
}

class Fish: Animal {
    override fileprivate func secret() -> Int { 2 }
    override fileprivate var hint: String { "fish" }
}

final class Shark: Fish {
    override fileprivate func secret() -> Int { super.secret() + 10 }
}

class Whale: Animal { override func secret() -> Int { 5 } }
