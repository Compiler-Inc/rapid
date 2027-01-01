enum Memory {
    nonisolated(unsafe) static private(set) var open: [String: Set<String>] = [:]
    nonisolated(unsafe) static fileprivate(set) var last: String?
    static private(set) var both: Int { get { count * 2 } set { count = newValue } }
    nonisolated(unsafe) static private var count = 1
    static func note(_ k: String, _ v: String) { open[k, default: []].insert(v); last = v; both += 1 }
}
nonisolated(unsafe) private(set) var total = 0
func add(_ n: Int) { total += n }
final class Holder { nonisolated(unsafe) private(set) static var made = 0; private(set) lazy var name = "n\(Self.made)"; init() { Self.made += 1 } }
struct Box<T> { private(set) var items: [T] = []; mutating func put(_ t: T) { items.append(t) } }
