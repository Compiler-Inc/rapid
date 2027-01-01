struct Reader {
    var reads = 0
    var attempts = 0

    mutating func next(_ value: Int?) -> Int? {
        attempts += 1
        return value
    }

    mutating func position(_ value: Int?) -> Int {
        guard let (row, column) = next(value).flatMap({ (r: $0 / 10, c: $0 % 10) }) else {
            return -1
        }
        reads += 1
        return row * 100 + column
    }

    mutating func check(_ value: Int?) -> Int {
        if let (first, _) = next(value).flatMap({ (a: $0, b: -1) }),
           let (second, _) = next(value).flatMap({ (a: $0 + first, b: -2) }) {
            reads += 1
            return second
        }
        return -2
    }
}

var reader = Reader()
print(reader.position(27), reader.position(nil))
print(reader.check(4), reader.check(nil), reader.reads)
print(reader.attempts)
