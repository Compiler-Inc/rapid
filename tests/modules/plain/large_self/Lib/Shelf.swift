/* Self needs more than four registers: it goes by address, with its type in place of what each parameter is. */
public protocol Named { func named(_ n: Int) -> String }
public struct Shelf<Key: Hashable, Item> {
    public var table: [Key: Item]? = nil
    public var before: Int? = 3
    public var list: [Item] = []
    public var count = 1
    public init(_ list: [Item], as key: Key.Type) { self.list = list }
    public var words: String { "\(Key.self) \(Item.self) \(list.count)" }
    public var twice: Int { get { count * 2 } set { count = newValue } }
    public subscript(i: Int) -> String { "\(Key.self)\(list[i])" }
    public func same<Other>(_ v: Other) -> (Other, String) { (v, "\(Key.self)") }
    public mutating func more(_ item: Item) { list.append(item); count += 1 }
}
extension Shelf: Named { public func named(_ n: Int) -> String { "named \(n) \(Item.self)" } }
extension Shelf where Item == Int { public func sum() -> Int { list.reduce(0, +) } }

public enum Parcel<Item> {
    case big(Int, Int, Int, Int, [Item]), none
    public var words: String {
        switch self {
        case .big(let a, _, _, _, let l): "\(a) \(l.count) \(Item.self)"
        case .none: "none \(Item.self)"
        }
    }
}
