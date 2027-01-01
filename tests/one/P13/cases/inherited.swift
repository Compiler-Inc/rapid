class First { func next() -> Int? }
final class Second: First, IteratorProtocol { typealias Element = Int }
struct Seconds: Sequence {
    typealias Element = Int
    typealias Iterator = Second
    func makeIterator() -> Second
}
class Third: IteratorProtocol {
    typealias Element = Int
    func next() -> Int?
}
class Fourth: Third {}
struct Fourths: Sequence {
    typealias Element = Int
    typealias Iterator = Fourth
    func makeIterator() -> Fourth
}
func seconds(_ s: Seconds, _ y: Int) -> Int {
    for x in s { return x }
    return y
}
func fourths(_ s: Fourths, _ y: Int) -> Int {
    for x in s { return x }
    return y
}
