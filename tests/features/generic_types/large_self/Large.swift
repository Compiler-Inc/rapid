/* Each of these needs more registers than a value may take, so it goes by address, and with it the type of self. */
protocol Named { func named(_ n: Int) -> String }
struct Problem: Error {}

struct Shelf<Key: Hashable, Item> {
    let before: Int? = 3
    var table: [Key: Item]? = nil
    var list: [Item]? = nil
    var count = 1

    var words: String { "\(Key.self) \(Item.self) \(table?.count ?? -1)" }
    var twice: Int { get { count * 2 } set { count = newValue } }
    subscript(i: Int) -> String { "\(Item.self)\(i)" }
    func run(_ f: (Int) -> Int) -> Int { f(count) }
    func same<Other>(_ v: Other) -> (Other, String) { (v, "\(Key.self)") }
    func fail() throws { throw Problem() }
    func later() async -> String { "later \(Item.self)" }
    consuming func end() -> String { "end \(Key.self)" }
    mutating func more() { count += 1 }
    static func of(_ s: Shelf) -> String { "\(Key.self) \(s.count)" }
}
extension Shelf: Named { func named(_ n: Int) -> String { "named \(n) \(Key.self)" } }
extension Shelf: Equatable where Item: Equatable {}
extension Shelf: Hashable where Item: Hashable {}
extension Shelf: Sequence { func makeIterator() -> AnyIterator<Int> { AnyIterator([1, 2].makeIterator()) } }

enum Parcel<Item> {
    case big(Int, Int, Int, Int, [Item]), none
    var words: String {
        switch self {
        case .big(let a, _, _, _, let l): "\(a) \(l.count) \(Item.self)"
        case .none: "none \(Item.self)"
        }
    }
}

struct Plain<Item> { var a = 1, b = 2, c = 3; var words: String { "\(Item.self) \(a)" } }        /* small enough */
