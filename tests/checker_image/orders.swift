import Foundation
struct Person { var name = "", age = 1, rank: Int? }
let people = [Person()]
let one = people.sorted(using: KeyPathComparator(\.age))
let two = people.sorted(using: [KeyPathComparator(\.age, order: .reverse), KeyPathComparator(\.name, comparator: String.StandardComparator.lexical)])
let three = people.sorted(using: SortDescriptor(\.rank))
let four = people.sorted(using: [SortDescriptor(\.name), SortDescriptor(\.age, order: .reverse)])

protocol Ordering { associatedtype Item; func before(_ a: Item, _ b: Item) -> Bool }
struct ByKey<Item, Key: Comparable>: Ordering {
    let key: (Item) -> Key
    init(_ key: @escaping (Item) -> Key) { self.key = key }
    func before(_ a: Item, _ b: Item) -> Bool { key(a) < key(b) }
}
struct Maybe<Item>: Ordering {
    init?(_ path: KeyPath<Item, Int>) { return nil }
    func before(_ a: Item, _ b: Item) -> Bool { false }
}
extension Maybe { init(all path: KeyPath<Item, Int>) { self.init(path)! } }
extension Array {
    func least<O: Ordering>(by order: O) -> Element? where O.Item == Element { self.min { order.before($0, $1) } }
}
let five = people.least(by: ByKey { $0.age })
let six = people.least(by: Maybe(all: \.age))
