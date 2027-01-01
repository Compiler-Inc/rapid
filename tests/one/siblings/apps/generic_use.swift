func pick<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func run() { print(pick(Row(id: 1, name: "a"), Row(id: 2, name: "a")), pick(Kind.a, .a), max(Rank.low, .high)) }
