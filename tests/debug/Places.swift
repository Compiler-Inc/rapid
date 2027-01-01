struct Late {
    var a: Int
    var word: Int
    {
        a + 1
    }
    var lines: Int {
        if a > 1 {
            return 1
        }
        return a
    }
    var watched: Int = 3 {
        willSet {
            note(newValue)
        }
        didSet {
            note(oldValue)
        }
    }
    subscript(i: Int) -> Int {
        get {
            a + i
        }
        nonmutating set {
            note(i + newValue)
        }
    }
    init(
        _ n: Int
    ) {
        a = n
        watched = n
    }
    init?(text: String) {
        guard let n = Int(text) else {
            return nil
        }
        self.init(n)
    }
}

func note(_ n: Int) {}

func nothing() {
}

func early(_ n: Int) {
    if n > 3 {
        return
    }
    note(n)
}

func loops(_ n: Int) -> Int {
    var found = 0
    outer: for i in 0..<n {
        for j in [1, 2, 3] where j != i {
            if j == 2 {
                continue outer
            }
            found += j
        }
        repeat {
            found += 1
        } while found % 3 != 0
    }
    defer {
        note(found)
    }
    switch (n, found) {
    case (0, _):
        found = 1
    case (let a, let b) where a < b:
        note(a)
        note(b)
    default:
        break
    }
    return found
}

func arguments(_ a: Int, _ b: Int, _ f: (Int) -> Int) -> Int {
    let sum = loops(
        a
    ) + loops(
        b
    )
    return f(sum)
        + f(a)
}

func closures(_ n: Int) -> Int {
    let one = arguments(n, 2) { $0 + 1 }
    let two = arguments(n, 3) { k in
        note(k)
        return k * 2
    }
    return one + two
}

func choose(_ n: Int?) -> String {
    let text = if let n {
        "number \(n)"
    } else {
        "none"
    }
    return n == nil ? "?" : text
}

enum Failure: Error { case bad, worse(Int) }

func fails(_ n: Int) throws(Failure) -> Int {
    if n == 0 {
        throw .bad
    }
    if n == 1 {
        throw Failure.worse(n)
    }
    return n
}

func catches(_ n: Int) -> Int {
    do {
        let a = try fails(n)
        let b = try fails(a - 1)
        return a + b
    } catch .bad {
        note(1)
    } catch {
        note(2)
    }
    return (try? fails(n)) ?? 0
}

class Base {
    var kept = [1, 2]
    let name: String
    init(name: String) {
        self.name = name
    }
    convenience init() {
        self.init(name: "x")
    }
    func touch() { kept.append(kept.count) }
    deinit { note(kept[0]) }
}

final class Derived: Base {
    var more: Int = loops(2)
    override init(name: String) {
        super.init(name: name + "!")
        more += 1
    }
    override func touch() {
        super.touch()
        kept[0] = more
    }
}
