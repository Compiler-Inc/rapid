enum Tagged {
    case int(Int)
}

final class Target<T> {
    var value: T?
}

struct Box<T> {
    let value: T
    func map<U>(_ f: (T) -> U) -> Box<U> { Box<U>(value: f(value)) }
    func forward(to target: Target<T>?) { target?.value = value }
}

func pair(_ flag: Bool) -> (key: Int, value: Int)? {
    flag ? (3, 7) : nil
}

let t = Target<Tagged>()
Box(value: 42).map { .int($0) }.forward(to: t)
let (k1, v1) = pair(true) ?? (9, nil)
let (k2, v2) = pair(false) ?? (9, nil)
let out: Int
if case .int(let n)? = t.value { out = n } else { out = -1 }
print(out, k1, v1 ?? -1, k2, v2 ?? -1)
