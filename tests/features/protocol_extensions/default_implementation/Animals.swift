protocol Animal {
    var name: String { get }
    var legs: Int { get }
    func sound() -> String
    func describe(_ times: Int) -> String
}

extension Animal {
    var legs: Int { return 4 }

    func sound() -> String {
        return "..."
    }

    func describe(_ times: Int) -> String {
        var text = "\(name) on \(legs) legs:"
        for _ in 0..<times {
            text += " " + sound()
        }
        return text
    }
}

struct Fish: Animal {
    let depth: Double
    let name: String
    let legs = 0
}

struct Dog: Animal {
    let age: Int8
    let name: String

    func sound() -> String {
        return age > 10 ? "wuff" : "yap"
    }
}
