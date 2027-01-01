enum E: Error { case boom }

func maybe(_ x: Int?) throws -> Int? {
    if x == 0 { throw E.boom }
    return x
}

func build(_ items: [String: Int]) -> [String: Int]? {
    if let copy: [String: Int] = try? items.reduce(into: [:]) { acc, pair in
        if pair.value < 0 { throw E.boom }
        acc[pair.key] = pair.value * 2
    } {
        return copy
    }
    return nil
}

let a = build(["x": 3]) ?? [:]
let b = build(["x": -1])
let c: Int? = try? maybe(7)
let d: Int? = try? maybe(nil)
print(a["x"] ?? -1, b == nil, c ?? -1, d == nil)
