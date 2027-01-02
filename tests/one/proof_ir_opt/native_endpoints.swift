struct Pair {
    let a: Int
    let b: Int
}

@inline(never)
func ends(_ a: [Pair]) -> Int {
    (a.first?.a ?? -1) + (a.last?.b ?? -2)
}

@inline(never)
func front(_ a: [Int?]) -> Int?? { a.first }

@inline(never)
func back(_ a: [UInt8]) -> UInt8? { a.last }

precondition(ends([]) == -3)
precondition(ends([Pair(a: 12, b: 3)]) == 15)
precondition(ends([Pair(a: 6, b: 8), Pair(a: 9, b: 4)]) == 10)
precondition(front([]) == nil)
if case .some(.none) = front([nil, 5]) {} else { preconditionFailure() }
precondition(back([]) == nil && back([1, 2, 255]) == 255)

final class Token {}
@inline(never)
func keep(_ a: [Token]) -> Token? { a.first }
var tokens = [Token()]
let saved = keep(tokens)
tokens.removeAll()
precondition(saved != nil)
print("ok")
