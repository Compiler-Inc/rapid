protocol Numbered {
    func read() -> Int
}

enum Variant<L, R> {
    case left(L)
    case right(R)

    func pick<T>(route actions: (a: (L) -> T, b: (R) -> T)) -> T {
        switch self {
        case .left(let x): return actions.a(x)
        case .right(let x): return actions.b(x)
        }
    }
}

extension Variant: Numbered where L: Numbered, R: Numbered {
    func read() -> Int {
        pick(route: (L.read, R.read))()
    }
}

struct Row: Numbered {
    var n: Int
    func read() -> Int { n }
}
struct Cell: Numbered {
    var n: Int
    func read() -> Int { n * 2 }
}
let left = Variant<Row, Cell>.left(Row(n: 7))
let right = Variant<Row, Cell>.right(Cell(n: 13))
func read(_ x: any Numbered) -> Int { x.read() }
print(read(left), read(right))
