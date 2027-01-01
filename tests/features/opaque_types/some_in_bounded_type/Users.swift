// Box, Leaf and Two ask something of their arguments, so they ask it of the unnamed parameters too.
func name(_ box: Box<some Named>) -> String { box.value.name }
func names(_ a: Box<some Named>, _ b: Box<some Named>, with c: some Named) -> String { "\(a.value.name) \(b.value.name) \(c.name)" }
func mixed<T: Named>(_ first: T, _ box: Box<some Named>, _ last: Box<T>) -> [String] { [first.name, box.value.name, last.value.name] }
func many(_ boxes: [Box<some Named>], or other: Leaf<some Named>?) -> String {
    boxes.map(\.value.name).joined(separator: "+") + " " + (other?.value.name ?? "none")
}
func pair(_ two: Two<some Shelf, Dog>) -> String { "\(two.shelf.items.count) \(two.one.name)" }
func called(_ make: () -> Box<some Named>) -> String { make().value.name }
func keys(_ sets: Set<some Hashable>) -> Int { sets.count }

struct Counter {
    var log: [String]
    init(_ box: Box<some Named>) { log = [box.value.name] }
    mutating func add(_ leaf: Leaf<some Named>, times: Int = 1) { for _ in 0..<times { log.append(leaf.value.name) } }
    subscript(_ box: Box<some Named>) -> Bool { log.contains(box.value.name) }
}

extension Box {
    func same(_ other: Box<some Named>) -> Bool { value.name == other.value.name }
    func both<T>(_ extra: T, _ other: Leaf<some Named>) -> String { "\(extra) \(value.name) \(other.value.name)" }
}

func change(_ box: inout Box<some Named>, _ body: (String) -> Void) { body(box.value.name) }
