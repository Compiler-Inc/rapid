final class NamePool {
    private var seen: Set<String> = []

    func reserve(_ base: String) -> String {
        if seen.insert(base).inserted {
            return base
        }
        var n = 1
        while !seen.insert("\(base)\(n)").inserted {
            n += 1
        }
        return "\(base)\(n)"
    }
}

struct Token {
    let label: String
}

struct Counter {
    let offset: Int
    func value(adding n: Int) -> Int { offset + n }
}

struct Record {
    let id: Int
    let pool = NamePool()
    let counter = Counter(offset: 10)
    let first: Token
    let second: String
    let total: Int

    init(id: Int) {
        self.id = id
        self.first = Token(label: pool.reserve("item"))
        self.second = self.pool.reserve("item")
        self.total = counter.value(adding: id)
    }

    func next(_ name: String) -> String {
        pool.reserve(name)
    }
}

struct WithNested {
    struct Inner {
        let base: Int
    }
    let inner = Inner(base: 7)
    let doubled: Int

    init() {
        self.doubled = inner.base * 2
    }
}
