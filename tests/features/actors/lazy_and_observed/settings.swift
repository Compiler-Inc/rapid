actor Settings {
    private var raw = 10
    lazy var squares: [Int] = (0..<raw).map { $0 * $0 }
    lazy var name = "settings"
    var level: Int { get { raw / 2 } set { raw = newValue * 2 } }
    var watched = 0 { didSet { changes.append(watched - oldValue) } }
    private(set) var changes: [Int] = []

    func work() -> Int {
        level += 1
        watched = 5
        watched += 3
        squares.append(raw)
        return raw
    }
}

class Base {
    var raw = 2
    lazy var pair: [Int] = [raw, raw]
    func count() -> Int { pair.count + pair[0] }
}

class Derived: Base {
    override func count() -> Int { super.count() * 10 }
}
