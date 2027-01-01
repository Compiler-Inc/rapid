/// $1 stands only in the index of a key path.
let pick: @Sendable ([Int], Int) -> Int = { $0[keyPath: \[Int].[$1]] }

func total(_ rows: [[String: Int]], _ name: String) -> Int {
    let add: (Int, [String: Int], String) -> Int = { $0 + ($1[keyPath: \.[$2]] ?? 0) }
    return rows.reduce(0) { add($0, $1, name) }
}
