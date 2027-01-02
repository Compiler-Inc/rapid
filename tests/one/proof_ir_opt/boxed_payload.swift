enum Stack<T> {
    case empty
    indirect case item(T, Stack<T>)
}

struct Reader<T> {
    var rest: Stack<T>

    @inline(never)
    mutating func pop() -> T? {
        guard case .item(let value, let tail) = rest else { return nil }
        rest = tail
        return value
    }
}

@inline(never)
func drain(_ values: Stack<Int>) -> [Int] {
    var reader = Reader(rest: values)
    var result: [Int] = []
    while let x = reader.pop() { result.append(x) }
    precondition(reader.pop() == nil)
    return result
}

let suffix = Stack<Int>.item(Int.min, .item(5, .empty))
let left = drain(.item(7, suffix))
let right = drain(.item(13, suffix))
precondition(left == [7, Int.min, 5] && right == [13, Int.min, 5])
precondition(drain(.empty).isEmpty)

var live = 0
final class Token {
    let id: Int
    init(_ id: Int) {
        self.id = id
        live += 1
    }
    deinit { live -= 1 }
}

@inline(never)
func shared() -> Int {
    var first = Reader<Token>(rest: .item(Token(3), .item(Token(8), .empty)))
    var other = first
    let a = first.pop()
    let b = other.pop()
    precondition(a === b && live == 2)
    let c = first.pop()
    precondition(c === other.pop() && first.pop() == nil)
    return a!.id + c!.id
}

precondition(shared() == 11 && live == 0)
print(left, right, live)
