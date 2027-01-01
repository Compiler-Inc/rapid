protocol Readable {
    init(from reader: inout Reader) throws
}

extension String: Readable {
    init(from reader: inout Reader) throws {
        self = try reader.read(String.self)
    }
}

extension Int: Readable {
    init(from reader: inout Reader) throws {
        self = try reader.read(Int.self)
    }
}

extension Array: Readable where Element: Readable {
    init(from reader: inout Reader) throws {
        self = try reader.read([Element].self)
    }
}

extension Optional: Readable where Wrapped: Readable {
    init(from reader: inout Reader) throws {
        self = try reader.read(Wrapped?.self)
    }
}

extension Dictionary: Readable where Key == String, Value: Readable {
    init(from reader: inout Reader) throws {
        self = try reader.read([String: Value].self)
    }
}

struct Reader {
    var log: [String] = []
    var nextInt = 7
    var nextString = "ok"

    mutating func read(_ type: String.Type) throws -> String {
        log.append("string")
        return nextString
    }

    mutating func read(_ type: Int.Type) throws -> Int {
        log.append("int")
        return nextInt
    }

    mutating func read<Value: Readable>(_ type: Value.Type) throws -> Value {
        log.append("value")
        return try Value(from: &self)
    }

    mutating func read<Value: Readable>(_ type: [Value].Type) throws -> [Value] {
        log.append("array")
        return [try Value(from: &self)]
    }

    mutating func read<Value: Readable>(_ type: Value?.Type) throws -> Value? {
        log.append("optional")
        return try Value(from: &self)
    }

    mutating func read<Value: Readable>(_ type: [String: Value].Type) throws -> [String: Value] {
        log.append("dict")
        return ["k": try Value(from: &self)]
    }
}

struct Entry: Readable, CustomStringConvertible {
    let label: String
    let count: Int

    var description: String { "\(label):\(count)" }

    init(from reader: inout Reader) throws {
        var label: String? = nil
        var count: Int? = nil
        label = try reader.read(String.self)
        count = try reader.read(Int.self)
        self.label = label ?? ""
        self.count = count ?? 0
    }
}

func run() throws {
    var reader = Reader()
    let entries: [Entry]? = try reader.read([Entry].self)
    let maybeEntry: Entry?? = try reader.read(Entry?.self)
    let table: [String: Entry]? = try reader.read([String: Entry].self)
    let tag: String? = try reader.read(String.self)
    let num: Int? = try reader.read(Int.self)
    print(entries?.count ?? -1, maybeEntry??.description ?? "nil", table?["k"]?.description ?? "nil", tag ?? "", num ?? 0)
    print(reader.log.joined(separator: ","))
}
