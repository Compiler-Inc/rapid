struct Add: Adjustment {
    static func edit(_ item: inout ((Int) -> Int)?, step: Int) {
        if let previous = item {
            item = { previous($0) + step }
        } else {
            item = { $0 * step }
        }
    }
}

func replace(_ f: inout (Int) -> Int) throws {
    let previous = f
    f = { previous($0) + 4 }
    throw Stop.here
}

func exchange(_ a: inout (Int) -> Int, _ b: inout (Int) -> Int) {
    let previous = b
    b = a
    a = { previous($0) * 3 }
}

func fresh(_ value: inout Int.Type) {
    value = Int.self
}

func run(_ n: Int) {
    let f: (Int) -> Int = { $0 + n }
    let g: (Int) -> Int = { $0 * n }
    print(changed(g, replace)(5))
    print(paired(f, g, exchange) { $0(5) })
    print(changed(Int.self, fresh) == Int.self)
}
