protocol Store { associatedtype Item; var items: [Item] { get set } }
extension Store { mutating func add(_ i: Item) -> Int { items.append(i); let n = items.count; return n } }
struct Names: Store { var items: [String] = [] }
func fill<S: Store>(_ s: inout S, _ i: S.Item) -> Int { let r = s.add(i); return r }
@main struct M { static func main() { var n = Names(); print(fill(&n, "a"), n.items) } }
