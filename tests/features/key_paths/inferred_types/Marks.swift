struct Mark { var size = 1; let code = 2; var name = "x"; subscript(i: Int) -> Int { i } }
final class Board { var width = 3 }

func same<T>(_ value: T) -> T { print(T.self); return value }

let size = \Mark.size
let mixed = [\Mark.size, \Mark.code]
let equal = [\Mark.size, \Mark.size]
let pair = (\Mark.size, 1)
let passed = same(\Mark.size)
let named = ["size": \Mark.size]
let width = \Board.width
let second = \Mark.[1]
let copied = size
let length = \Mark.name.count
let maybe = Optional(\Mark.size)

struct Table {
    static let path = \Mark.size
    let first = \Mark.size
    var other = \Mark.code
    lazy var late = \Mark.name
}
