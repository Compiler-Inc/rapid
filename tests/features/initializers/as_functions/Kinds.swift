struct Token {
    let id: Int

    init(_ id: Int) {
        self.id = id
    }

    init?(positive id: Int) {
        if id < 0 { return nil }
        self.id = id
    }

    init(limited id: Int) throws {
        if id > 2 { throw Limit() }
        self.id = id
    }
}

struct Limit: Error {}

class Record {
    let id: Int

    init(_ id: Int) {
        self.id = id
    }

    required init(required id: Int) {
        self.id = id
    }

    var name: String { return "record \(id)" }
}

class Special: Record {
    override var name: String { return "special \(id)" }
}

struct Holder<Value> {
    let value: Value

    init(_ value: Value) {
        self.value = value
    }
}

enum Mode: String {
    case fast, slow
}

protocol Scaled {
    init(scaling value: Int)
    var value: Int { get }
}

struct Tenfold: Scaled {
    let value: Int

    init(scaling value: Int) {
        self.value = value * 10
    }
}
