struct Pair<Element> {
    private var left: Element
    private var right: Element
    private var reversed: Bool
    private(set) var updates: Int

    var values: (Element, Element) {
        @storageRestrictions(initializes: right, left, updates, accesses: reversed)
        init(pair) {
            let zero = { () -> Int in return 0 }
            updates = zero()
            defer { print("ready", reversed) }
            if reversed {
                left = pair.1
                right = pair.0
                return
            }
            left = pair.0
            right = pair.1
        }
        get { (left, right) }
        set {
            left = newValue.0
            right = newValue.1
            updates += 1
        }
    }

    init(_ a: Element, _ b: Element, reversed: Bool) {
        self.reversed = reversed
        values = (a, b)
    }
}

final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
}
