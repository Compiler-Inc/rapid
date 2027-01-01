final class LeafItem {
    let label: String
    init(_ label: String) { self.label = label }

    static var fallback: Self {
        Self("fallback")
    }
}

class BaseItem {
    let code: Int
    required init(_ code: Int) { self.code = code }

    static var zero: Self {
        Self(0)
    }
}

final class SubItem: BaseItem {}

enum Slot {
    case leaf(LeafItem)
    case base(BaseItem)
}

func makeSlots() -> [Slot] {
    [.leaf(.fallback), .base(.zero)]
}
