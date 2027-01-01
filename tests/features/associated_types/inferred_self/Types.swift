protocol Source {
    associatedtype Output: Stable
}

protocol Stable: Source where Self == Output {
    var weight: Int { get }
}

struct Sample<Value>: Stable {
    var value: Value
    var weight: Int
}

final class Token: Stable {
    let weight: Int
    init(_ weight: Int) { self.weight = weight }
}

struct Reader: Source {
    typealias Output = Token
}
