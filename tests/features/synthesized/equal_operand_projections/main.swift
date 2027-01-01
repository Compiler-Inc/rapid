protocol Keyed {
    associatedtype Key: Hashable
    var key: Key { get }
}

func ==<T: Keyed>(a: T, b: T) -> Bool {
    a.key == b.key
}

func ==<T, U>(a: T, b: U) -> Bool where T: Keyed, U: Keyed, T.Key == U.Key {
    false
}

struct Record: Keyed, Hashable {
    let key: Int
    let label: String
    func hash(into hasher: inout Hasher) { hasher.combine(key) }
}

func equal<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }

let a = Record(key: 2, label: "left")
let b = Record(key: 2, label: "right")
let c = Record(key: 3, label: "left")
print(equal(a, b), equal(a, c), a.hashValue == b.hashValue)
