struct Board {
    var cells = [1, 2]
    private var last = 3
    var sum: Int { cells.reduce(last, +) }

    static func inside() -> [Board] { [Board(cells: [7], last: 4), Board(cells: [8]), Board()] }
}

struct Half {
    var n: Int
    private var last = 30
    var sum: Int { n + last }

    static func inside() -> Half { Half(n: 1, last: 2) }
}

struct Mixed {
    private var a: Int
    fileprivate var b = 2
    var c = 3
    var sum: Int { a * 100 + b * 10 + c }

    static func inside() -> [Mixed] { [Mixed(a: 1), Mixed(a: 1, c: 5), Mixed(a: 4, b: 5, c: 6)] }
}

struct Shared {
    fileprivate var a = 1
    var b: Int
    private let c = 4
    var sum: Int { a * 100 + b * 10 + c }
}

struct Notes {
    private var text: String?
    private(set) var count = 1
    var name = "none"
    var all: String { "\(text ?? "nothing") \(count) \(name)" }
}

func sharedHere() -> [Shared] { [Shared(b: 2), Shared(a: 7, b: 2)] }

private extension Int { var mark: String { "shapes \(self)" } }
func markInShapes() -> String { 1.mark }
