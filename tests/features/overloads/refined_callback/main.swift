protocol Source {
    associatedtype Value
}
protocol Receiver: Source {
    associatedtype Input
}

struct SourceResult<T> { let score: Int }
struct ReceiverResult<T> { let score: Int }

extension Source {
    func convert<T>(using key: Int, _ body: @escaping (Value) -> T) -> SourceResult<T> {
        SourceResult<T>(score: key)
    }
}
extension Receiver {
    func convert<T>(using key: Int, _ body: @escaping (Input) throws -> T) -> ReceiverResult<T> {
        ReceiverResult<T>(score: key * 2)
    }
}

struct Token: Receiver {
    typealias Value = String
    typealias Input = Int
}

struct Counter: Receiver {
    typealias Value = Int
    typealias Input = Int
}

func double(_ value: Int) -> Int { value * 2 }
func length(_ value: String) -> Int { value.count }

let token = Token()
let a = token.convert(using: 3) { _ in 8 }
let b = token.convert(using: 4, { _ in "x" })
let c = token.convert(using: 5, length)
let d: SourceResult<Int> = token.convert(using: 6) { _ in 0 }
print(a.score, b.score, c.score, d.score)
let e = Counter().convert(using: 7, double)
let f = token.convert(using: 8) { (key: String) in key.count }
print(e.score, f.score)
