private struct Data {
    var first: Int
    var second: Int
    var third: Int
    var total: Int { first + second + third }
}

private struct Run {
    var count: Int
    var weight: Double
    var active: Bool
}

fileprivate struct Slot {
    var label: String
    var code: Int
}

fileprivate final class Box {
    var value: Int
    var name: String
    init(value: Int, name: String) {
        self.value = value
        self.name = name
    }
}

fileprivate enum Packet {
    case pair(Int, Int)
    case flag(Bool)

    func describe() -> String {
        switch self {
        case .pair(let a, let b): return "pair(\(a),\(b))"
        case .flag(let f): return "flag(\(f))"
        }
    }
}

func alphaSummary() -> String {
    let d = Data(first: 10, second: 20, third: 30)
    let r = Run(count: 3, weight: 2.5, active: true)
    let s = Slot(label: "alpha", code: 7)
    let b = Box(value: 42, name: "boxA")
    let p1 = Packet.pair(4, 9)
    let p2 = Packet.flag(false)
    return "\(d.total)|\(r.count),\(r.weight),\(r.active)|\(s.label):\(s.code)|\(b.name)=\(b.value)|\(p1.describe()),\(p2.describe())"
}
