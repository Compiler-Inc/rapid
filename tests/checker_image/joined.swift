import Foundation
enum Suit: CaseIterable { case x, y }
enum Card: Equatable { case plain(Suit, Int), joker }
extension Sequence where Element: Sequence {
    func flat() -> [Element.Element] { [] }
    func glue<S: Sequence>(sep: S) -> [Element.Element] where S.Element == Element.Element { [] }
}
class Node {
    let id: Int
    required init(copying other: Node) { id = other.id }
    init(id: Int) { self.id = id }
}
final class Tagged: Node {
    required init(copying other: Node) { super.init(copying: other) }
    override init(id: Int) { super.init(id: id) }
}
let hand: [Card] = [.joker]
let deck: [Card] = [.joker] + Suit.allCases.flatMap { s in (1...3).map { .plain(s, $0) } }
let more = hand + [.joker, .plain(.x, 1)]
let front = [.joker] + hand
let numbered = hand + (1...3).map { .plain(.y, $0) }
let several: [Card] = [.joker] + [.joker] + [.plain(.x, 2)]
let letters = ["ab", "cd"].flat()
let glued = ["ab", "cd"].glue(sep: [Character("a")])
let strings = [["ab"], ["cd"]].flat()
let unique = Set(["ab"]).flat()
let numbers = [[1, 2], [3]].flat()
let doubles: [Double] = [[1, 2], [3]].flat()
let close = 0.1 + 0.2 == 0.3
let other = 0.3 == 0.1 + 0.2
let mixed = 1 + 2 < 0.1 + 0.2
let range = 0.1 + 0.2 ... 0.5 ~= 0.4
let copy = Tagged(copying: Node(id: 0))
let tagged = Tagged(id: 1)
