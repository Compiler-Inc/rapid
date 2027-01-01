// What is done with the result of a call has a say in which overload is called.
struct Many {
    func list() -> [Int] { [1] }
    func list() -> Set<Int> { [1] }
    func keyed() -> [Int] { [1] }
    func keyed() -> [String: Int] { [:] }
    func value() -> Int { 1 }
    func value() -> String { "" }
    func maybe() -> [Int]? { nil }
    func maybe() -> Int { 1 }
    subscript(_ i: Int) -> [Int] { [i] }
    subscript(_ i: Int) -> String { "" }
}
let many = Many(), numbers = [3, 1, 2], things: [Any] = [1, "a"]
let thing = things.reversed()[0]
let sum = numbers.reversed()[0] + 1
let count = numbers.reversed().count
let first = numbers.reversed().first
let tail = numbers.reversed()[1...]
let mapped = numbers.lazy.map { $0 + 1 }[0]
let twice = numbers.sorted().reversed()[0].description
let room = numbers.reversed().capacity
let kept = numbers.lazy.filter { $0 > 1 }.capacity
let element = many.list()[0]
let subset = many.list().isSubset(of: [1])
let looked = many.keyed()["a"]
let at = many.keyed()[0]
let keys = many.keyed().keys.count
let upper = many.value().uppercased()
let size = many.value().magnitude
let chained = many.maybe()?[0]
let counted = many.maybe()?.count
let inner = many[0][0]
let letters = many[0].uppercased()
let wrapped = (many.keyed())["a"]
