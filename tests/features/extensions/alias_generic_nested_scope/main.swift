public protocol Locatable {
    static var label: String { get }
}

extension Space.Table: Locatable {
    public static var label: String { "table" }
}

let t: Space.Table = ["k": (Space.Box(Space.Item(4)), Space.Item(2))]
let pair = t["k"]!
print(Space.Table.label, pair.0.value.value, pair.1.value)
