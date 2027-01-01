struct Count: Sequence, IteratorProtocol { mutating func next() -> Int? { return nil } }
struct Pair: Sequence { func makeIterator() -> Count { return Count() } }
class Walk: IteratorProtocol { func next() -> Int? { return nil } }
class Box: Sequence { func makeIterator() -> Walk { return Walk() } }
final class Shut: Sequence { func makeIterator() -> Walk { return Walk() } }
func note(_ n: Int) {}
func itself(_ s: Count) { for n in s { note(n) } }
func other(_ s: Pair) { for n in s { note(n) } }
func object(_ s: Box) { for n in s { note(n) } }
func shut(_ s: Shut) { for n in s { note(n) } }
func generic<S: Sequence>(_ s: S) where S.Element == Int { for n in s { note(n) } }
func wide(_ s: Pair) { for n: Int? in s { look(n) } }
func look(_ n: Int?) {}
