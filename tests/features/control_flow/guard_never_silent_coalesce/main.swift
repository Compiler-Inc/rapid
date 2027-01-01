enum Mode: String { case alpha }

let input: [String]? = ["alpha"]
let empty: [String]? = nil
let a: [Mode] = input?.compactMap {
    guard let m = Mode(rawValue: $0) else { fatalError("bad") }
    return m
} ?? [.alpha]
let b: [Mode] = empty?.compactMap {
    guard let m = Mode(rawValue: $0) else { fatalError("bad") }
    return m
} ?? [.alpha]
print(a.count)
print(b.count)
