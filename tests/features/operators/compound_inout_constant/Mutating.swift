final class Counter {
    var value = 0
    static func += (left: Counter, right: Int) { left.value += right }
    static func += (left: inout Counter, right: String) { left = Counter() }
}

func update() {
    let counter = Counter()
    counter += "reset"
}
