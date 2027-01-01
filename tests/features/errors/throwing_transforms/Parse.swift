struct TooLarge: Error {
    let value: Int
}

struct Position: Error {
    let line: Int, column: Int, offset: Int, length: Int
    let text: String
}

func checked(_ value: Int) throws -> Int {
    if value > 5 { throw TooLarge(value: value) }
    return value
}

func doubled(_ values: [Int]) throws -> [Int] {
    return try values.map { try checked($0) * 2 }
}

func kept(_ values: [Int]) throws -> [Int] {
    return try values.map(checked)
}

func passed(_ values: [Int], _ change: (Int) throws -> Int) throws -> [Int] {
    return try values.map(change)
}

func one(_ value: Int?) throws -> Int? {
    return try value.map { try checked($0) }
}

func flat(_ value: Int?) throws -> Int? {
    return try value.flatMap { try checked($0) }
}
